/*
 * wave.c - the waveform output device, milestone 16.28.
 *
 * MMSYSTEM's waveOut half, over the mixer milestone 12.10 built. What a
 * program does with it is one loop: open a device for a format, prepare
 * a buffer, write it, be told when the device has finished with it, and
 * write the next one. Everything here is that loop and the refusals
 * around it.
 *
 * **WHAT MAKES THIS DIFFERENT FROM voice.c**, which is the other thing
 * in this kernel that makes a noise: the SOUND module takes a NOTE and
 * synthesises it, so the samples are ours and there is nothing to
 * schedule. Here the samples are the PROGRAM's, in the program's own
 * memory, and the whole interface is about who owns a buffer at which
 * moment. That is what prepare and unprepare are for.
 */

#include "task.h"
#include "mmsys.h"
#include "seg.h"
#include "serial.h"
#include "snd.h"
#include "thread.h"
#include "timer.h"
#include "user.h"
#include "win16.h"
#include "win16kernel.h"
#include "win16seg.h"

/* ------------------------------------------------------------------ */
/* The queue                                                          */
/*                                                                    */
/* A device holds the buffers a program has written to it, in order.   */
/* Four is what a program of the era double- or triple-buffered with;  */
/* eight leaves room and is announced when it fills rather than being  */
/* silently dropped, on the terms every other table here follows.      */
/* ------------------------------------------------------------------ */

#define WAVE_DEVS   4
#define WAVE_QUEUE  8

/* Frames staged per feed. The samples are copied rather than handed to
   the mixer in place, for two reasons that are both real: a WAVEHDR's
   buffer may begin at an odd address and this kernel makes no unaligned
   assumptions, and an eight-bit WAVE has to be widened anyway. */
#define WAVE_STAGE  512

struct wqe {
    DWORD           hdr;        /* the caller's WAVEHDR, far           */
    const uint8_t  *data;       /* its buffer, resolved once           */
    uint32_t        len;        /* bytes                               */
    uint32_t        fed;        /* bytes handed to the mixer so far    */
};

struct wave_dev {
    int                used;
    int                owner;   /* opened while a 16-bit task ran      */

    struct snd_stream *stream;
    uint16_t           channels;
    uint16_t           bits;
    uint32_t           rate;
    uint16_t           align;   /* bytes per frame                     */

    DWORD              callback;
    DWORD              flags;
    DWORD              instance;

    struct wqe         q[WAVE_QUEUE];
    int                head;
    int                count;

    /*
     * Finished buffers waiting to be handed back. **THE TIMER FILLS
     * THIS AND THE MESSAGE LOOP EMPTIES IT**, which is the one
     * structural decision in this file - see wave_deliver.
     */
    DWORD              done[WAVE_QUEUE];
    int                ndone;

    int                paused;
    uint32_t           played;  /* bytes handed to the mixer, total    */
};

static struct wave_dev g_dev[WAVE_DEVS];
static uint32_t        g_completed;
static int             g_feeding;

/* ------------------------------------------------------------------ */

static struct wave_dev *dev_of(WORD h)
{
    unsigned i = (unsigned)h;

    if (i < 1 || i > WAVE_DEVS) return 0;
    return g_dev[i - 1].used ? &g_dev[i - 1] : 0;
}

static WORD handle_of(struct wave_dev *d)
{
    return (WORD)((d - g_dev) + 1);
}


/* ------------------------------------------------------------------ */
/* The census                                                         */
/*                                                                    */
/* `waveOutGetNumDevs` is wanted by SEVEN binaries where every other   */
/* waveOut entry point is wanted by two, because five of those seven   */
/* ask it and nothing else: it is not part of playing a sound, it is   */
/* "does this machine have a sound card", asked by a program deciding  */
/* whether to grey a menu item.                                       */
/* ------------------------------------------------------------------ */

WORD W16WaveOutGetNumDevs(void)
{
    return snd_available() ? 1 : 0;
}

/*
 * **AND THE REST OF THE CENSUS ANSWERS ZERO, WHICH IS TRUE RATHER THAN
 * CONVENIENT.** There is no capture path in `ac97.c` - snd.h says so in
 * its first paragraph - so there is no wave input device; and there is
 * no MIDI synthesiser and no auxiliary line. A program that asks and is
 * told zero greys its Record button, which is the right screen.
 */
WORD W16WaveInGetNumDevs(void)  { return 0; }
WORD W16MidiInGetNumDevs(void)  { return 0; }
WORD W16AuxGetNumDevs(void)     { return 0; }

/*
 * The version MMSYSTEM reports. 3.10 in the high and low bytes, which
 * is what Windows 3.11's own MMSYSTEM answered - the multimedia
 * extensions were versioned with Windows rather than separately after
 * they were folded in.
 */
WORD W16MMSystemGetVersion(void)
{
    return 0x030A;
}

/*
 * timeGetTime, and it is the most-wanted entry point in the whole
 * module: ten of the twenty-one binaries that import from MMSYSTEM
 * call it, and not one of them is a shipped desktop application. The
 * biggest number in a module is not always the module's subject.
 *
 * It is milliseconds since the system started, which this kernel has
 * had since milestone 2 - so there is one clock rather than a second
 * one that drifts, which is the rule `GetSystemMetrics` has followed
 * since 16.6.
 */
DWORD W16TimeGetTime(void)
{
    return timer_ms();
}

/* ------------------------------------------------------------------ */
/* Opening                                                            */
/* ------------------------------------------------------------------ */

/*
 * **WAVE_FORMAT_QUERY IS THE SAME CALL WITH NOTHING OPENED**, which is
 * how a program asks "could you play this" without committing - and it
 * is why the format check has to happen before anything is allocated
 * rather than as a side effect of allocating it.
 */
static WORD format_ok(const struct pcmwaveformat16 *f)
{
    if (f->wf.wFormatTag != WAVE_FORMAT_PCM) return WAVERR_BADFORMAT;
    if (f->wf.nChannels != 1 && f->wf.nChannels != 2)
        return WAVERR_BADFORMAT;
    if (f->wBitsPerSample != 8 && f->wBitsPerSample != 16)
        return WAVERR_BADFORMAT;
    if (f->wf.nSamplesPerSec < 1000 || f->wf.nSamplesPerSec > 96000)
        return WAVERR_BADFORMAT;
    return MMSYSERR_NOERROR;
}

/*
 * The door native code uses, and it is the same code the entry point
 * dispatches to rather than a second implementation - which is the rule
 * 16.16 set with `listbox_add`, for the reason it set it: a second
 * implementation is a thing that can disagree with the first.
 *
 * `mci.c` is the caller. It plays a file the kernel read, so its
 * samples are a flat kernel pointer rather than a far one, and it has
 * no WAVEHDR at all - there is no program on the other side of this
 * device to be told anything.
 */
static struct wave_dev *wave_take(const struct pcmwaveformat16 *f)
{
    struct wave_dev *d = 0;
    int i;

    for (i = 0; i < WAVE_DEVS; i++)
        if (!g_dev[i].used) { d = &g_dev[i]; break; }

    if (!d) {
        kprintf("wave: %d devices open, no room for another\n", WAVE_DEVS);
        return 0;
    }

    d->stream = snd_open(f->wf.nSamplesPerSec, f->wf.nChannels);
    if (!d->stream) return 0;

    d->used     = 1;
    d->owner    = task_cur();
    d->channels = f->wf.nChannels;
    d->bits     = f->wBitsPerSample;
    d->rate     = f->wf.nSamplesPerSec;
    d->align    = (uint16_t)(f->wf.nChannels * (f->wBitsPerSample / 8));
    d->callback = 0;
    d->flags    = 0;
    d->instance = 0;
    d->head = d->count = d->ndone = 0;
    d->paused = 0;
    d->played = 0;
    return d;
}

WORD wave_open_native(uint32_t rate, uint16_t channels, uint16_t bits)
{
    struct pcmwaveformat16 f;
    struct wave_dev *d;

    if (!snd_available()) return 0;

    f.wf.wFormatTag      = WAVE_FORMAT_PCM;
    f.wf.nChannels       = channels;
    f.wf.nSamplesPerSec  = rate;
    f.wf.nAvgBytesPerSec = rate * channels * (bits / 8);
    f.wf.nBlockAlign     = (WORD)(channels * (bits / 8));
    f.wBitsPerSample     = bits;

    if (format_ok(&f) != MMSYSERR_NOERROR) return 0;

    d = wave_take(&f);
    if (!d) return 0;

    kprintf("wave: device %d open for the kernel, %u Hz %u ch %u bit\n",
            (int)handle_of(d), (uint32_t)rate, (uint32_t)channels,
            (uint32_t)bits);
    return handle_of(d);
}

/*
 * **A NATIVE WRITE HAS NO HEADER, AND A ZERO `hdr` IS WHAT SAYS SO.**
 * `wave_deliver` writes WHDR_DONE through `w16_ptr(hdr)` and posts to
 * `d->callback`; with both zero it has nothing to write and nobody to
 * tell, which is exactly right - the kernel finds out by asking
 * `wave_position`, and nothing about the queue needs a second shape.
 */
int wave_write_native(WORD h, const uint8_t *data, uint32_t len)
{
    struct wave_dev *d = dev_of(h);
    struct wqe *e;

    if (!d || !data || !len) return 0;
    if (d->count >= WAVE_QUEUE) return 0;

    e = &d->q[(d->head + d->count) % WAVE_QUEUE];
    e->hdr  = 0;
    e->data = data;
    e->len  = len;
    e->fed  = 0;
    d->count++;
    return 1;
}

/* Bytes of the CALLER's own format handed to the mixer so far, which is
   what `waveOutGetPosition` answers with and for the same reason: a
   transport bar divides it by nAvgBytesPerSec. */
uint32_t wave_position(WORD h)
{
    struct wave_dev *d = dev_of(h);

    return d ? d->played : 0;
}

/* Whether there is anything left to feed. Note what this is NOT: the
   card still holds up to a period's worth after the queue empties, so
   this says the device has finished READING rather than that the last
   sample has been heard. */
int wave_busy(WORD h)
{
    struct wave_dev *d = dev_of(h);

    return d ? (d->count != 0) : 0;
}

WORD W16WaveOutOpen(DWORD lphwo, WORD id, DWORD lpfmt,
                    DWORD callback, DWORD instance, DWORD flags)
{
    const struct pcmwaveformat16 *f;
    struct wave_dev *d = 0;
    WORD err;

    f = (const struct pcmwaveformat16 *)w16_ptr(lpfmt);
    if (!f) return MMSYSERR_INVALPARAM;

    /* WAVE_MAPPER means "whichever device can play this", and with one
       device that is the same question as "device 0". */
    if (id != 0 && id != WAVE_MAPPER) return MMSYSERR_BADDEVICEID;

    /*
     * **AND THE DEVICE IS ASKED ABOUT BEFORE THE FORMAT IS**, including
     * for a query. A machine with no card answering "yes, I could play
     * that" is a program told to go ahead and then refused at the open,
     * which is the wrong order to find out in: WAVE_FORMAT_QUERY is a
     * question about a DEVICE and there is not one.
     */
    if (!snd_available()) return MMSYSERR_NODRIVER;

    err = format_ok(f);
    if (err) return err;
    if (flags & WAVE_FORMAT_QUERY) return MMSYSERR_NOERROR;

    /*
     * **THE STREAM IS OPENED AT THE WAVE'S OWN RATE AND CHANNEL COUNT**,
     * which `wave_take` does, because that is what `snd.c` exists to
     * absorb: it resamples and duplicates on the way in, so an 11025 Hz
     * mono recording and a 44100 Hz stereo one are both simply written.
     * What this file has to convert is the one thing the mixer does not
     * know about, which is eight-bit samples.
     */
    d = wave_take(f);
    if (!d) return MMSYSERR_ALLOCATED;

    d->callback = callback;
    d->flags    = flags;
    d->instance = instance;

    if ((flags & CALLBACK_TYPEMASK) == CALLBACK_FUNCTION ||
        (flags & CALLBACK_TYPEMASK) == CALLBACK_TASK)
        kprintf("wave: callback kind 0x%x is not delivered, only a "
                "window is\n",
                (uint32_t)((flags & CALLBACK_TYPEMASK) >> 16));

    if (lphwo) {
        WORD *out = (WORD *)w16_ptr(lphwo);
        if (out) *out = handle_of(d);
    }

    kprintf("wave: device %d open, %u Hz %u ch %u bit\n",
            (int)handle_of(d), (uint32_t)d->rate,
            (uint32_t)d->channels, (uint32_t)d->bits);
    return MMSYSERR_NOERROR;
}

/*
 * **CLOSING A DEVICE THAT STILL HOLDS A BUFFER IS REFUSED**, and that
 * is the contract rather than tidiness: the buffers belong to the
 * PROGRAM, and a close that succeeded while the device still had one
 * would leave it about to free memory something is reading. A program
 * calls waveOutReset first, which is why that call exists.
 */
WORD W16WaveOutClose(WORD h)
{
    struct wave_dev *d = dev_of(h);

    if (!d) return MMSYSERR_INVALHANDLE;
    if (d->count || d->ndone) return WAVERR_STILLPLAYING;

    snd_close(d->stream);
    d->used   = 0;
    d->stream = 0;
    return MMSYSERR_NOERROR;
}

/* ------------------------------------------------------------------ */
/* Buffers                                                            */
/* ------------------------------------------------------------------ */

/*
 * **PREPARE AND UNPREPARE ARE A FLAG HERE, AND THAT IS A TRUE ANSWER
 * RATHER THAN A STUB.** What they did in 1993 was page-lock the buffer
 * so that a DMA controller could reach it while the program was
 * switched out - the same problem `LockSegment` solved for code, and
 * 16.3 settled that one the same way: a lock over something that cannot
 * move has already succeeded.
 *
 * Nothing here moves. A Win16 program's memory is described by a
 * selector, the mixer is fed by this kernel's own timer out of that
 * memory, and there is no separate DMA engine that could miss it. So
 * what is left of the promise is the part with content, which is that
 * a buffer must be prepared before it is written - and a program that
 * forgets is told WAVERR_UNPREPARED rather than quietly working here
 * and failing on a real machine.
 */
WORD W16WaveOutPrepareHeader(WORD h, DWORD lphdr, WORD size)
{
    struct wave_dev *d = dev_of(h);
    struct wavehdr16 *w;

    if (!d) return MMSYSERR_INVALHANDLE;
    if (size < sizeof(struct wavehdr16)) return MMSYSERR_INVALPARAM;

    w = (struct wavehdr16 *)w16_ptr(lphdr);
    if (!w) return MMSYSERR_INVALPARAM;

    w->dwFlags |= WHDR_PREPARED;
    w->dwFlags &= ~(DWORD)(WHDR_DONE | WHDR_INQUEUE);
    return MMSYSERR_NOERROR;
}

WORD W16WaveOutUnprepareHeader(WORD h, DWORD lphdr, WORD size)
{
    struct wave_dev *d = dev_of(h);
    struct wavehdr16 *w;

    if (!d) return MMSYSERR_INVALHANDLE;
    if (size < sizeof(struct wavehdr16)) return MMSYSERR_INVALPARAM;

    w = (struct wavehdr16 *)w16_ptr(lphdr);
    if (!w) return MMSYSERR_INVALPARAM;

    /* A buffer the device still holds cannot be given back. */
    if (w->dwFlags & WHDR_INQUEUE) return WAVERR_STILLPLAYING;

    w->dwFlags &= ~(DWORD)WHDR_PREPARED;
    return MMSYSERR_NOERROR;
}

WORD W16WaveOutWrite(WORD h, DWORD lphdr, WORD size)
{
    struct wave_dev *d = dev_of(h);
    struct wavehdr16 *w;
    struct wqe *e;
    const uint8_t *data;

    if (!d) return MMSYSERR_INVALHANDLE;
    if (size < sizeof(struct wavehdr16)) return MMSYSERR_INVALPARAM;

    w = (struct wavehdr16 *)w16_ptr(lphdr);
    if (!w) return MMSYSERR_INVALPARAM;
    if (!(w->dwFlags & WHDR_PREPARED)) return WAVERR_UNPREPARED;
    if (w->dwFlags & WHDR_INQUEUE) return WAVERR_STILLPLAYING;

    if (d->count >= WAVE_QUEUE) {
        kprintf("wave: device %d queue full at %d buffers\n",
                (int)h, WAVE_QUEUE);
        return MMSYSERR_ALLOCATED;
    }

    data = (const uint8_t *)w16_ptr(w->lpData);
    if (!data) return MMSYSERR_INVALPARAM;

    /*
     * **THE BUFFER IS RESOLVED TO A FLAT ADDRESS ONCE, HERE.** The feed
     * runs in the timer interrupt, and resolving a far pointer there
     * would mean walking the LDT from interrupt context on every tick
     * for something that cannot have changed: a program may not touch a
     * header while WHDR_INQUEUE is set, which is exactly what that flag
     * promises.
     */
    e = &d->q[(d->head + d->count) % WAVE_QUEUE];
    e->hdr  = lphdr;
    e->data = data;
    e->len  = w->dwBufferLength;
    e->fed  = 0;
    d->count++;

    w->dwFlags |=  (DWORD)WHDR_INQUEUE;
    w->dwFlags &= ~(DWORD)WHDR_DONE;
    return MMSYSERR_NOERROR;
}

/*
 * Stop, and give every buffer back. A program calls this before closing
 * and when the user presses Stop, and in both cases what it needs is
 * for its own memory to stop being read - so the queue is emptied here
 * and the headers are handed back through the ordinary notification
 * path rather than being marked done behind the program's back.
 */
WORD W16WaveOutReset(WORD h)
{
    struct wave_dev *d = dev_of(h);
    int i;

    if (!d) return MMSYSERR_INVALHANDLE;

    for (i = 0; i < d->count; i++) {
        struct wqe *e = &d->q[(d->head + i) % WAVE_QUEUE];

        if (d->ndone < WAVE_QUEUE) d->done[d->ndone++] = e->hdr;
    }
    d->count  = 0;
    d->head   = 0;
    d->paused = 0;
    return MMSYSERR_NOERROR;
}

WORD W16WaveOutPause(WORD h)
{
    struct wave_dev *d = dev_of(h);

    if (!d) return MMSYSERR_INVALHANDLE;
    d->paused = 1;
    return MMSYSERR_NOERROR;
}

WORD W16WaveOutRestart(WORD h)
{
    struct wave_dev *d = dev_of(h);

    if (!d) return MMSYSERR_INVALHANDLE;
    d->paused = 0;
    return MMSYSERR_NOERROR;
}

WORD W16WaveOutGetID(WORD h, DWORD lpid)
{
    struct wave_dev *d = dev_of(h);
    WORD *out;

    if (!d) return MMSYSERR_INVALHANDLE;
    out = (WORD *)w16_ptr(lpid);
    if (!out) return MMSYSERR_INVALPARAM;
    *out = 0;                           /* one device, and it is zero */
    return MMSYSERR_NOERROR;
}

/* ------------------------------------------------------------------ */
/* What the device says about itself                                  */
/* ------------------------------------------------------------------ */

static void put_name(char *dst, const char *src, int n)
{
    int i = 0;

    while (i < n - 1 && src[i]) { dst[i] = src[i]; i++; }
    while (i < n) dst[i++] = 0;
}

WORD W16WaveOutGetDevCaps(WORD id, DWORD lpcaps, WORD size)
{
    struct waveoutcaps16 *c;

    if (id != 0 && id != WAVE_MAPPER) return MMSYSERR_BADDEVICEID;
    if (!snd_available()) return MMSYSERR_NODRIVER;
    if (size < sizeof(struct waveoutcaps16)) return MMSYSERR_INVALPARAM;

    c = (struct waveoutcaps16 *)w16_ptr(lpcaps);
    if (!c) return MMSYSERR_INVALPARAM;

    c->wMid            = 0;
    c->wPid            = 0;
    c->vDriverVersion  = 0x0100;
    put_name(c->szPname, snd_driver_name(), MM_MAXPNAMELEN);

    /*
     * **EVERY FORMAT, AND THAT IS NOT OPTIMISM.** The twelve the era
     * defined are three rates by two channel counts by two sample
     * widths, and `snd.c` resamples and duplicates on the way in while
     * this file widens eight-bit samples - so there is no combination
     * among them that is refused. A device that understated this would
     * send a program looking for a format nobody needs to convert to.
     */
    c->dwFormats       = WAVE_FORMAT_ALL;
    c->wChannels       = 2;
    c->dwSupport       = 0;     /* no volume, pitch or playback rate */
    return MMSYSERR_NOERROR;
}

/*
 * **THE POSITION IS IN BYTES OF THE PROGRAM'S OWN FORMAT**, not in
 * frames and not in the mixer's. A program showing a transport bar
 * divides it by nAvgBytesPerSec, so a count in anything else puts the
 * bar in the wrong place - and `played` is therefore accumulated as
 * bytes taken out of the caller's buffers rather than as samples
 * written to the card.
 *
 * MMTIME is a union with its kind in the first word, and the caller
 * ASKS for a kind by setting it before the call. Only TIME_BYTES and
 * TIME_SAMPLES are answered; anything else is answered in bytes with
 * wType changed to say so, which is what the interface requires and is
 * the reason wType is an in-out field rather than an output.
 */
#define TIME_MS         0x0001
#define TIME_SAMPLES    0x0002
#define TIME_BYTES      0x0004

WORD W16WaveOutGetPosition(WORD h, DWORD lpmmt, WORD size)
{
    struct wave_dev *d = dev_of(h);
    WORD *ty;
    DWORD *val;

    if (!d) return MMSYSERR_INVALHANDLE;
    if (size < 8) return MMSYSERR_INVALPARAM;

    ty = (WORD *)w16_ptr(lpmmt);
    if (!ty) return MMSYSERR_INVALPARAM;
    val = (DWORD *)((uint8_t *)ty + 4);     /* MMTIME pads to a DWORD */

    switch (*ty) {
    case TIME_SAMPLES:
        *val = d->align ? d->played / d->align : 0;
        break;
    case TIME_MS:
        *val = (d->align && d->rate)
             ? (DWORD)(((uint64_t)d->played * 1000u) / (d->align * d->rate))
             : 0;
        break;
    default:
        *ty  = TIME_BYTES;
        *val = d->played;
        break;
    }
    return MMSYSERR_NOERROR;
}

/*
 * The four calls a program may make that this device cannot honour, and
 * each is refused by name rather than answered with a lie. Volume, pitch
 * and playback rate are things a 1993 card had in hardware; the mixer
 * here has none of them, and `dwSupport` above says so - so a program
 * that read the capabilities never asks, and one that asks anyway is
 * told the truth rather than having its request silently dropped.
 */
WORD W16WaveOutGetVolume(WORD id, DWORD lp)
{
    (void)id; (void)lp; return MMSYSERR_NOTSUPPORTED;
}
WORD W16WaveOutSetVolume(WORD id, DWORD v)
{
    (void)id; (void)v; return MMSYSERR_NOTSUPPORTED;
}
WORD W16WaveOutGetPitch(WORD h, DWORD lp)
{
    (void)h; (void)lp; return MMSYSERR_NOTSUPPORTED;
}
WORD W16WaveOutSetPitch(WORD h, DWORD v)
{
    (void)h; (void)v; return MMSYSERR_NOTSUPPORTED;
}

/*
 * And the input half, which is a refusal for a reason rather than an
 * omission: `ac97.c` is playback only, so there is no device to open.
 * `waveInGetNumDevs` answers zero above, which is what a program checks
 * first - and these say the same thing to one that did not.
 */
WORD W16WaveInOpen(DWORD a, WORD b, DWORD c, DWORD d, DWORD e, DWORD f)
{
    (void)a; (void)b; (void)c; (void)d; (void)e; (void)f;
    return MMSYSERR_NODRIVER;
}
WORD W16WaveInGetDevCaps(WORD a, DWORD b, WORD c)
{
    (void)a; (void)b; (void)c; return MMSYSERR_BADDEVICEID;
}
WORD W16WaveInClose(WORD h)             { (void)h; return MMSYSERR_INVALHANDLE; }
WORD W16WaveInStart(WORD h)             { (void)h; return MMSYSERR_INVALHANDLE; }
WORD W16WaveInStop(WORD h)              { (void)h; return MMSYSERR_INVALHANDLE; }
WORD W16WaveInReset(WORD h)             { (void)h; return MMSYSERR_INVALHANDLE; }

WORD W16WaveInAddBuffer(WORD h, DWORD p, WORD n)
{
    (void)h; (void)p; (void)n; return MMSYSERR_INVALHANDLE;
}
WORD W16WaveInPrepareHeader(WORD h, DWORD p, WORD n)
{
    (void)h; (void)p; (void)n; return MMSYSERR_INVALHANDLE;
}
WORD W16WaveInUnprepareHeader(WORD h, DWORD p, WORD n)
{
    (void)h; (void)p; (void)n; return MMSYSERR_INVALHANDLE;
}
WORD W16WaveInGetPosition(WORD h, DWORD p, WORD n)
{
    (void)h; (void)p; (void)n; return MMSYSERR_INVALHANDLE;
}
WORD W16WaveInGetID(WORD h, DWORD p)
{
    (void)h; (void)p; return MMSYSERR_INVALHANDLE;
}

/*
 * The error text a program shows the user, one sentence per documented
 * code. The codes are the interface; the sentences are this project's
 * own words for what each code means - and a code nobody defined is
 * refused with MMSYSERR_BADERRNUM rather than given an invented one.
 */
WORD W16WaveOutGetErrorText(WORD err, DWORD lptext, WORD size)
{
    static const char *const msg[] = {
        "No error.",
        "An error from outside MMSYSTEM, with no description.",
        "No device has that number.",
        "The device's driver is switched off.",
        "Something else is using the device.",
        "That is not an open device.",
        "This computer has no driver for the device.",
        "There is not enough memory for that.",
        "The device cannot do that.",
        "No error has that number.",
        "A flag passed to the device is not one it knows.",
        "A value passed to the device is not one it accepts.",
    };
    static const char *const werr[] = {
        "The device cannot play sound in that format.",
        "That cannot be done while sound is still playing.",
        "The buffer was not prepared before it was used.",
        "This device opens only with WAVE_ALLOWSYNC.",
    };
    const char *s;
    char *out;
    int i;

    if (err <= MMSYSERR_INVALPARAM)          s = msg[err];
    else if (err >= WAVERR_BADFORMAT &&
             err <= WAVERR_SYNC)             s = werr[err - WAVERR_BADFORMAT];
    else                                     return MMSYSERR_BADERRNUM;

    out = (char *)w16_ptr(lptext);
    if (!out || !size) return MMSYSERR_INVALPARAM;

    for (i = 0; i < size - 1 && s[i]; i++) out[i] = s[i];
    out[i] = 0;
    return MMSYSERR_NOERROR;
}

/* ------------------------------------------------------------------ */
/* The feed                                                           */
/* ------------------------------------------------------------------ */

/*
 * One sample, out of the program's buffer and into the mixer's format.
 *
 * **EIGHT-BIT WAVE SAMPLES ARE UNSIGNED AND SIXTEEN-BIT ONES ARE
 * SIGNED**, which is the one thing about the format that catches
 * everybody: 0x80 is silence in one and a loud sample in the other.
 * Reading them with the wrong sign gives a recording that plays at full
 * volume with a square-wave buzz under it - recognisably the right
 * sound and plainly wrong.
 *
 * It is a function rather than two loops written out inside the feed so
 * that `wave_selftest` can check it against numbers worked out on
 * paper. **This is the one part of this file that nothing above the
 * boundary can see**: what comes out of it goes to a card nobody inside
 * this machine can hear, so a conversion that was wrong would produce a
 * device that passed every check a program can make.
 */
static int16_t wave_sample(int bits, const uint8_t *p, uint32_t i)
{
    if (bits == 8) return (int16_t)(((int)p[i] - 128) << 8);

    /* Byte at a time, because a WAVEHDR's buffer may begin at an odd
       address and this kernel makes no unaligned assumptions. */
    return (int16_t)((uint16_t)p[i * 2] | ((uint16_t)p[i * 2 + 1] << 8));
}

/*
 * One device's turn. Takes as much of the head buffer as the mixer has
 * room for, converting eight-bit samples on the way, and reports
 * whether the buffer is finished with.
 */
static int feed_one(struct wave_dev *d)
{
    static int16_t stage[WAVE_STAGE * SND_CHANNELS];
    struct wqe *e;
    uint32_t room, left, frames, i, n;

    if (!d->count || d->paused) return 0;

    e = &d->q[d->head];
    left = e->len - e->fed;
    if (!left) return 1;

    room = snd_room(d->stream);
    if (!room) return 0;

    frames = left / d->align;
    if (frames > room)        frames = room;
    if (frames > WAVE_STAGE)  frames = WAVE_STAGE;
    if (!frames) {
        /* A trailing part-frame cannot be played and must not stall the
           queue behind it: the buffer is finished with. */
        e->fed = e->len;
        return 1;
    }

    n = frames * d->channels;
    {
        const uint8_t *p = e->data + e->fed;

        for (i = 0; i < n; i++)
            stage[i] = wave_sample(d->bits, p, i);
    }

    n = snd_write(d->stream, stage, frames);
    e->fed    += n * d->align;
    d->played += n * d->align;

    return e->fed >= e->len;
}

/*
 * **FED FROM THE TIMER**, which is where `voice.c` is fed from and for
 * the same reason it records: a Win16 task is never preempted here, so
 * a feed that ran only when the program asked for a message would
 * stutter for as long as the program was busy between two GetMessage
 * calls. Audio is the one thing in this system that cannot wait for
 * the application to be polite.
 */
void wave_tick(void)
{
    int i;

    if (g_feeding) return;
    g_feeding = 1;

    for (i = 0; i < WAVE_DEVS; i++) {
        struct wave_dev *d = &g_dev[i];

        if (!d->used) continue;

        while (d->count && feed_one(d)) {
            struct wqe *e = &d->q[d->head];

            /*
             * **THE BUFFER IS RECORDED AS FINISHED AND NOT MARKED SO.**
             * Setting WHDR_DONE is a write into the PROGRAM's memory
             * through its own selector, and the notification after it
             * is a PostMessage - and `msgq.c` already records why
             * neither belongs in an interrupt: a Win16 task is never
             * preempted, so posting from here would append to a queue
             * the program may be walking. The timer decides that a
             * buffer is done; `wave_deliver` says so.
             */
            if (d->ndone < WAVE_QUEUE) d->done[d->ndone++] = e->hdr;
            d->head = (d->head + 1) % WAVE_QUEUE;
            d->count--;
            g_completed++;
        }
    }

    g_feeding = 0;
}

/*
 * And the other half, from the message loop. This is the only place a
 * finished buffer is written back to or announced, which is what keeps
 * every touch of the program's own memory outside interrupt context.
 */
void wave_deliver(void)
{
    int i, j;

    for (i = 0; i < WAVE_DEVS; i++) {
        struct wave_dev *d = &g_dev[i];
        DWORD hdrs[WAVE_QUEUE];
        int n;

        if (!d->used || !d->ndone) continue;

        /* Taken out before anything is called, because a notification
           runs the program's code and it may write to this device. */
        n = d->ndone;
        for (j = 0; j < n; j++) hdrs[j] = d->done[j];
        d->ndone = 0;

        for (j = 0; j < n; j++) {
            struct wavehdr16 *w = (struct wavehdr16 *)w16_ptr(hdrs[j]);

            if (w) {
                w->dwFlags &= ~(DWORD)WHDR_INQUEUE;
                w->dwFlags |=  (DWORD)WHDR_DONE;
            }

            if ((d->flags & CALLBACK_TYPEMASK) == CALLBACK_WINDOW &&
                d->callback)
                PostMessage((HWND)(WORD)d->callback, MM_WOM_DONE,
                            (WPARAM)handle_of(d), (LPARAM)hdrs[j]);
        }
    }
}

/*
 * A device a task opened goes when the task does - the ninth instance
 * of the shape this file keeps recording, and the third time the sweep
 * was written beside the table rather than after the bug.
 *
 * It matters more here than for most of them: a queued buffer is a
 * POINTER INTO THE PROGRAM'S memory, resolved when it was written, and
 * the selector behind it is freed when the task ends. A device left
 * open would be the timer reading a descriptor that has been recycled,
 * every hundredth of a second, for ever.
 */
void wave_task_ended(int task)
{
    int i, n = 0;

    for (i = 0; i < WAVE_DEVS; i++) {
        struct wave_dev *d = &g_dev[i];

        if (!d->used || !task || d->owner != task) continue;
        snd_close(d->stream);
        d->used   = 0;
        d->stream = 0;
        d->count  = d->ndone = 0;
        n++;
    }
    if (n) kprintf("wave: %d device(s) closed with the task\n", n);
}

uint32_t wave_completed(void)
{
    return g_completed;
}

void wave_init(void)
{
    kprintf("wave: %d output device(s), %d buffers deep\n",
            (int)W16WaveOutGetNumDevs(), WAVE_QUEUE);
}

/* ------------------------------------------------------------------ */
/* The check                                                          */
/*                                                                    */
/* **WHAT IS HERE IS WHAT `apitest.exe` CANNOT SEE.** The pass in that */
/* module checks the boundary - that a 1993 program's WAVEHDR is the   */
/* same thirty-two bytes as this file's, that the census answers, that */
/* every refusal has the documented number - which is the DCB argument */
/* 16.26 made and is the half a 16-bit program is the only witness to. */
/*                                                                    */
/* Three things are only visible from this side, and they are the      */
/* three this check is for:                                           */
/*                                                                    */
/*  - **the conversion**, because what comes out of it goes to a card  */
/*    nobody inside this machine can hear;                            */
/*  - **the drain**, which cannot happen unless the timer is calling   */
/*    the tick and the mixer is taking the frames - 16.14's standard   */
/*    for the note queue, and 12.10's before it: ask the hardware      */
/*    whether it moved;                                               */
/*  - **and the split between the two halves**, which is the one       */
/*    structural decision in this file. A buffer the timer has finished*/
/*    with is not DONE until the message loop says so, and the only    */
/*    way to tell that from a device that marks it in the interrupt is */
/*    to look in between.                                             */
/* ------------------------------------------------------------------ */

/* Where each thing sits in the one Win16 segment this check allocates.
   A real program would allocate several; one is enough here and keeps
   every far pointer in it derived from the same selector, which is what
   `w16_ptr` is being asked to resolve. */
#define WS_FMT      0u                  /* PCMWAVEFORMAT, 16 bytes     */
#define WS_HANDLE   16u                 /* the WORD waveOutOpen fills  */
#define WS_HDR      24u                 /* WAVEHDR, 32 bytes           */
#define WS_MMTIME   64u                 /* an MMTIME, 8 bytes          */
#define WS_TEXT     80u                 /* room for an error string    */
#define WS_DATA     256u                /* the samples                 */
#define WS_SAMPLES  256u                /* 8-bit mono: 23ms at 11025   */
#define WS_BLOCK    1024u

void wave_selftest(void)
{
    struct pcmwaveformat16 *f;
    struct wavehdr16 *w;
    uint8_t *base;
    WORD sel, h;
    DWORD seg;
    uint32_t before;
    int score = 0, spins, i;

    /*
     * Said out loud rather than skipped silently, which is the rule
     * `snd_selftest` follows for the same reason: a check that does not
     * run reads exactly like a check that passed.
     */
    if (!snd_available()) {
        kprintf("wave: no sound card, device check skipped\n");
        return;
    }

    sel = W16GlobalAlloc(0x0040 /* GMEM_ZEROINIT */, WS_BLOCK);
    if (!sel) { kprintf("wave: selftest has no memory\n"); return; }

    seg  = (DWORD)sel << 16;
    base = (uint8_t *)w16_ptr(seg);
    if (!base) {
        kprintf("wave: selftest, selector 0x%04x is not ours\n",
                (unsigned)sel);
        W16GlobalFree(sel);
        return;
    }

    f = (struct pcmwaveformat16 *)(base + WS_FMT);
    w = (struct wavehdr16 *)(base + WS_HDR);

    /*
     * 1. **THE CONVERSION, AGAINST NUMBERS WORKED OUT ON PAPER.** An
     *    eight-bit sample is unsigned about 0x80 and a sixteen-bit one
     *    is signed little-endian, so silence is 0x80 in the first and
     *    0x0000 in the second. A reader that treated eight-bit samples
     *    as signed answers 0 for 0x00 and -128 for 0x80, and both of
     *    those are plausible numbers.
     */
    {
        static const uint8_t eight[3] = { 0x00, 0x80, 0xFF };
        static const uint8_t pair[4]  = { 0x34, 0x12, 0x00, 0x80 };

        if (wave_sample(8, eight, 0) == -32768
            && wave_sample(8, eight, 1) == 0
            && wave_sample(8, eight, 2) == 32512
            && wave_sample(16, pair, 0) == 0x1234
            && wave_sample(16, pair, 1) == -32768)
            score += 1;
    }

    /*
     * 2. The census agrees with itself: one output device because there
     *    is a card, the MIDI synthesiser that plays through it (milestone
     *    29), and nothing else - no capture path and no auxiliary line.
     *    An input device that answered one would be a recording that
     *    looks like it worked.
     */
    if (W16WaveOutGetNumDevs() == 1 && W16WaveInGetNumDevs() == 0
        && W16MidiOutGetNumDevs() == 1 && W16MidiInGetNumDevs() == 0
        && W16AuxGetNumDevs() == 0)
        score += 2;

    /* The format everything below plays: eight-bit mono, which is also
       the case that needs converting. */
    f->wf.wFormatTag      = WAVE_FORMAT_PCM;
    f->wf.nChannels       = 1;
    f->wf.nSamplesPerSec  = 11025;
    f->wf.nAvgBytesPerSec = 11025;
    f->wf.nBlockAlign     = 1;
    f->wBitsPerSample     = 8;

    /*
     * 3. **WAVE_FORMAT_QUERY OPENS NOTHING**, which is how a program
     *    asks "could you play this" without committing - and a query
     *    that allocated a device would leak one per question. The
     *    handle word is left alone, so it is still zero afterwards.
     */
    if (W16WaveOutOpen(seg + WS_HANDLE, 0, seg + WS_FMT, 0, 0,
                       WAVE_FORMAT_QUERY) == MMSYSERR_NOERROR
        && *(WORD *)(base + WS_HANDLE) == 0)
        score += 4;

    /*
     * 4. And a format that cannot be played is refused as
     *    WAVERR_BADFORMAT rather than generically, because that is what
     *    a program shows the user through waveOutGetErrorText. Three
     *    ways to be wrong: not PCM, a width nobody has, and a rate off
     *    the end of the range.
     */
    {
        WORD bad = 0;

        f->wf.wFormatTag = 2;
        bad |= W16WaveOutOpen(0, 0, seg + WS_FMT, 0, 0, WAVE_FORMAT_QUERY)
               != WAVERR_BADFORMAT;
        f->wf.wFormatTag = WAVE_FORMAT_PCM;

        f->wBitsPerSample = 24;
        bad |= W16WaveOutOpen(0, 0, seg + WS_FMT, 0, 0, WAVE_FORMAT_QUERY)
               != WAVERR_BADFORMAT;
        f->wBitsPerSample = 8;

        f->wf.nSamplesPerSec = 200000;
        bad |= W16WaveOutOpen(0, 0, seg + WS_FMT, 0, 0, WAVE_FORMAT_QUERY)
               != WAVERR_BADFORMAT;
        f->wf.nSamplesPerSec = 11025;

        /* And a device that is not there is a different refusal. */
        bad |= W16WaveOutOpen(0, 7, seg + WS_FMT, 0, 0, WAVE_FORMAT_QUERY)
               != MMSYSERR_BADDEVICEID;

        if (!bad) score += 8;
    }

    /* 5. Opening for real, and the handle comes back through the
          caller's own far pointer rather than as a return value. */
    if (W16WaveOutOpen(seg + WS_HANDLE, WAVE_MAPPER, seg + WS_FMT, 0, 0, 0)
        != MMSYSERR_NOERROR) {
        kprintf("wave: selftest could not open the device\n");
        W16GlobalFree(sel);
        return;
    }
    h = *(WORD *)(base + WS_HANDLE);
    if (h) score += 16;

    /* A ramp, so that what is played is not silence and the buffer has
       every part of the eight-bit range in it. */
    for (i = 0; i < (int)WS_SAMPLES; i++)
        base[WS_DATA + i] = (uint8_t)i;

    w->lpData         = seg + WS_DATA;
    w->dwBufferLength = WS_SAMPLES;
    w->dwFlags        = 0;

    /*
     * 6. **AN UNPREPARED BUFFER IS REFUSED**, which is the whole of what
     *    is left of prepare on a system where nothing moves - see the
     *    note above W16WaveOutPrepareHeader. A device that accepted one
     *    would work here and fail on a real machine.
     */
    if (W16WaveOutWrite(h, seg + WS_HDR, sizeof(struct wavehdr16))
        == WAVERR_UNPREPARED)
        score += 32;

    if (W16WaveOutPrepareHeader(h, seg + WS_HDR, sizeof(struct wavehdr16))
        == MMSYSERR_NOERROR && (w->dwFlags & WHDR_PREPARED))
        score += 64;

    if (W16WaveOutWrite(h, seg + WS_HDR, sizeof(struct wavehdr16))
        != MMSYSERR_NOERROR) {
        kprintf("wave: selftest could not write a buffer\n");
        W16WaveOutReset(h);
        W16WaveOutClose(h);
        W16GlobalFree(sel);
        return;
    }

    /*
     * 7. **A BUFFER THE DEVICE HOLDS BELONGS TO THE DEVICE.** It is
     *    INQUEUE and not DONE, it cannot be unprepared, it cannot be
     *    written again, and the device cannot be closed round it - the
     *    last of those is the one that matters, because a close that
     *    succeeded would leave the program about to free memory the
     *    timer is reading.
     */
    if ((w->dwFlags & WHDR_INQUEUE) && !(w->dwFlags & WHDR_DONE)
        && W16WaveOutUnprepareHeader(h, seg + WS_HDR,
                                     sizeof(struct wavehdr16))
           == WAVERR_STILLPLAYING
        && W16WaveOutWrite(h, seg + WS_HDR, sizeof(struct wavehdr16))
           == WAVERR_STILLPLAYING
        && W16WaveOutClose(h) == WAVERR_STILLPLAYING)
        score += 128;

    /*
     * 8. **THE QUEUE DRAINS, AND ONLY THE TIMER CAN DRAIN IT.** Nothing
     *    on this path calls `wave_tick`, so a count that moves says the
     *    interrupt is arriving AND the mixer is taking the frames -
     *    which is the standard 12.10 set when it found a card that had
     *    played its ring exactly once with the interrupt still masked.
     *
     *    Three seconds BY THE CLOCK for a buffer that is twenty-three
     *    milliseconds, because the mixer's own ring has to turn over
     *    before it has room for it. It was two hundred sleeps, and one
     *    boot in eleven under TCG ran out of it in milestone 21; then a
     *    thousand, which ran out once in 23 and once in 42 - a thousand
     *    one-millisecond sleeps being longer than a second on an
     *    emulated machine with four processors busy. A fixed wait
     *    outgrown rather than a buffer lost, the loop leaving as soon as
     *    the count moves.
     */
    before = wave_completed();
    {
        uint32_t t0 = timer_ms();

        for (spins = 0; timer_ms() - t0 < 3000; spins++) {
            thread_sleep(1);
            if (wave_completed() != before) break;
        }
    }

    if (wave_completed() != before) score += 256;

    /*
     * 9. **AND IT IS STILL NOT DONE**, which is the structural check and
     *    the only place the split between the two halves is visible. The
     *    timer has finished with this buffer - check 8 says so - and the
     *    program has not been told, because saying so writes into the
     *    program's own memory and posts a message, and neither belongs
     *    in an interrupt.
     */
    if (!(w->dwFlags & WHDR_DONE) && (w->dwFlags & WHDR_INQUEUE))
        score += 512;

    /*
     * 10. **AND THE MESSAGE LOOP IS WHAT SAYS SO.** PeekMessage rather
     *     than `wave_deliver` on purpose: what is being checked is that
     *     the delivery is wired into the calls every message loop makes
     *     rather than merely existing, which is the rule 16.7 had to
     *     learn about everything else the system does per message.
     */
    {
        MSG m;

        /* Filtered to the one message this device would raise, so that
           a peek taken for its side effect cannot take somebody else's
           message out of the queue on the way past. */
        PeekMessage(&m, 0, MM_WOM_DONE, MM_WOM_DONE, 0);
    }

    if ((w->dwFlags & WHDR_DONE) && !(w->dwFlags & WHDR_INQUEUE))
        score += 1024;

    /*
     * 11. **THE POSITION IS IN THE PROGRAM'S OWN BYTES**, because a
     *     transport bar divides it by nAvgBytesPerSec. At one byte a
     *     frame the sample count is the same number, which is why the
     *     rate and the width above were chosen to make the two agree
     *     only if both are read - a device answering in frames would
     *     pass this and fail on a stereo sixteen-bit wave.
     */
    {
        WORD  *ty  = (WORD *)(base + WS_MMTIME);
        DWORD *val = (DWORD *)(base + WS_MMTIME + 4);

        *ty = TIME_BYTES;
        if (W16WaveOutGetPosition(h, seg + WS_MMTIME, 8) == MMSYSERR_NOERROR
            && *val == WS_SAMPLES)
            score += 2048;

        /*
         * 12. And a kind nobody answers comes back as TIME_BYTES with
         *     wType CHANGED to say so, which is why that field is
         *     in-out rather than an output - a program reads it back to
         *     find out what it was given.
         */
        *ty = 0x0020 /* TIME_SMPTE */;
        if (W16WaveOutGetPosition(h, seg + WS_MMTIME, 8) == MMSYSERR_NOERROR
            && *ty == TIME_BYTES && *val == WS_SAMPLES)
            score += 4096;
    }

    /*
     * 13. Unprepared now that the device has given it back, and the
     *     device closes - and afterwards the handle names nothing,
     *     which is what says it was really released rather than merely
     *     forgotten.
     */
    if (W16WaveOutUnprepareHeader(h, seg + WS_HDR,
                                  sizeof(struct wavehdr16))
        == MMSYSERR_NOERROR
        && !(w->dwFlags & WHDR_PREPARED)
        && W16WaveOutClose(h) == MMSYSERR_NOERROR
        && W16WaveOutClose(h) == MMSYSERR_INVALHANDLE)
        score += 8192;

    /*
     * 14. And the error text a program shows the user: a defined code
     *     answers, and one nobody defined is refused rather than given
     *     an invented sentence.
     */
    {
        char *t = (char *)(base + WS_TEXT);

        t[0] = 0;
        if (W16WaveOutGetErrorText(WAVERR_UNPREPARED, seg + WS_TEXT, 64)
            == MMSYSERR_NOERROR
            && t[0] == 'T'
            && W16WaveOutGetErrorText(99, seg + WS_TEXT, 64)
               == MMSYSERR_BADERRNUM)
            score += 16384;
    }

    W16GlobalFree(sel);

    kprintf("wave: selftest %s, %d of 32767\n",
            score == 32767 ? "OK" : "FAILED", score);
}
