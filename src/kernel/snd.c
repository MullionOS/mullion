/*
 * snd.c - the mixer.
 *
 * Adding sounds together is one line; everything around it is the work.
 * A stream has its own rate and its own idea of when it will be written
 * to, the hardware has neither, and the mixer is what reconciles them.
 *
 * Two decisions worth stating because they are the ones that would be
 * argued with later:
 *
 * CLIPPING, not wrapping. Two loud sounds added together overflow, and a
 * sum that wraps turns a moment of loudness into a burst of noise that
 * sounds like a fault in the hardware. Saturating is what every mixer
 * does and it is barely more code.
 *
 * SILENCE IS NOT AN ERROR. A period the mixer has nothing for is filled
 * with zeroes and played. Stopping the hardware because a stream ran dry
 * means a click on every gap, and restarting it is slower than letting
 * it idle.
 */

#include "snd.h"
#include "mem.h"
#include "kalloc.h"
#include "thread.h"
#include "io.h"
#include "serial.h"
#include "vfs.h"
#include "riff.h"

/* Frames a stream can hold before a writer has to wait: sixteen periods,
   about 340 milliseconds at 48kHz. Four was enough for an application
   writing in period-sized lumps and not for a DOS game's card, which is
   advanced in bursts of up to 58 ms and overran it - see snd_cushion. */
#define STREAM_FRAMES  (SND_PERIOD * 16)

struct snd_stream {
    int      in_use;
    uint32_t rate;
    uint32_t channels;

    int16_t *ring;              /* STREAM_FRAMES frames, stereo */
    uint32_t head, tail;        /* in frames */

    /*
     * Resampling by nearest neighbour, as a fixed-point step through
     * the source. `pos` is 16.16, so a rate ratio is exact to about one
     * part in 65536 and the error does not accumulate across periods.
     */
    uint32_t step;
    uint32_t pos;

    /* What became of what was written, said when the stream closes:
       the one account of a sound nobody inside the machine can hear. */
    uint32_t written, dropped, dry, clips0;

    uint32_t cushion;           /* 0, or what to wait for - snd_cushion */
    int      priming;
    int16_t  last_l, last_r;    /* held while it waits */
};

static struct snd_stream  g_streams[SND_STREAMS];
static uint32_t           g_clips;      /* samples the sum saturated */
static struct snd_driver *g_driver;

/* ------------------------------------------------------------------ */

static uint32_t ring_used(const struct snd_stream *s)
{
    return (s->head - s->tail) & (STREAM_FRAMES - 1);
}

static uint32_t ring_free(const struct snd_stream *s)
{
    return STREAM_FRAMES - 1 - ring_used(s);
}

int snd_available(void) { return g_driver != NULL; }

const char *snd_driver_name(void)
{
    return g_driver ? g_driver->name : "none";
}

int snd_init(void)
{
    int i;

    for (i = 0; i < SND_STREAMS; i++) g_streams[i].in_use = 0;

    /* AC'97 is what QEMU's default machine has; HD Audio is what the
       target machine has, since 14.6. One mixer above both. */
    if ((ac97_init(&g_driver) != 0 || !g_driver) &&
        (hda_init(&g_driver) != 0 || !g_driver)) {
        kprintf("snd: no sound hardware found\n");
        g_driver = NULL;
        return -1;
    }

    kprintf("snd: %s, %d Hz stereo, %d frame periods\n",
            g_driver->name, SND_RATE, SND_PERIOD);
    return 0;
}

/* ------------------------------------------------------------------ */

struct snd_stream *snd_open(uint32_t rate, uint32_t channels)
{
    struct snd_stream *s = NULL;
    int i;

    if (!g_driver) return NULL;
    if (channels != 1 && channels != 2) return NULL;
    if (rate < 4000 || rate > 192000) return NULL;

    for (i = 0; i < SND_STREAMS; i++)
        if (!g_streams[i].in_use) { s = &g_streams[i]; break; }

    if (!s) {
        kprintf("snd: all %d streams are open\n", SND_STREAMS);
        return NULL;
    }

    s->ring = (int16_t *)kalloc(STREAM_FRAMES * 2 * sizeof(int16_t));
    if (!s->ring) return NULL;

    s->in_use   = 1;
    s->rate     = rate;
    s->channels = channels;
    s->head     = 0;
    s->tail     = 0;
    s->pos      = 0;
    s->step     = (uint32_t)(((uint64_t)rate << 16) / SND_RATE);
    s->written  = s->dropped = s->dry = 0;
    s->cushion  = 0;
    s->priming  = 0;
    s->last_l   = s->last_r = 0;
    s->clips0   = g_clips;

    return s;
}

void snd_close(struct snd_stream *s)
{
    uint64_t flags;

    if (!s || !s->in_use) return;

    if (s->written)
        kprintf("snd: a %u Hz stream closed: %u frames written, %u lost "
                "for want of room, %u missing when it ran dry; %u samples "
                "of the sum saturated meanwhile\n", s->rate, s->written,
                s->dropped, s->dry, g_clips - s->clips0);
    flags = irq_save();
    s->in_use = 0;
    irq_restore(flags);

    kfree(s->ring);
    s->ring = NULL;
}

void snd_cushion(struct snd_stream *s, uint32_t frames)
{
    uint64_t flags;

    if (!s || !s->in_use) return;
    if (frames > STREAM_FRAMES / 4) frames = STREAM_FRAMES / 4;
    flags = irq_save();
    s->cushion = frames;
    s->priming = 1;
    irq_restore(flags);
}

uint32_t snd_room(struct snd_stream *s)
{
    uint32_t n;
    uint64_t flags;

    if (!s || !s->in_use) return 0;
    flags = irq_save();
    n = ring_free(s);
    irq_restore(flags);
    return n;
}

uint32_t snd_write(struct snd_stream *s, const int16_t *frames,
                   uint32_t count)
{
    uint32_t taken = 0;
    uint64_t flags;

    if (!s || !s->in_use || !frames) return 0;

    flags = irq_save();

    while (taken < count && ring_free(s)) {
        int16_t l = frames[taken * s->channels];
        int16_t r = (s->channels == 2) ? frames[taken * 2 + 1] : l;

        s->ring[s->head * 2]     = l;
        s->ring[s->head * 2 + 1] = r;
        s->head = (s->head + 1) & (STREAM_FRAMES - 1);
        taken++;
    }
    s->written += taken;
    s->dropped += count - taken;

    irq_restore(flags);
    return taken;
}

/* ------------------------------------------------------------------ */

static int16_t clip(int32_t v)
{
    if (v > 32767) { g_clips++; return 32767; }
    if (v < -32768) { g_clips++; return -32768; }
    return (int16_t)v;
}

/*
 * One period. Runs from the driver's interrupt, so it allocates
 * nothing, waits for nothing, and touches only what it was given.
 */
static int16_t *g_cap;
static volatile uint32_t g_capn, g_capmax;  /* in frames, stereo */

void snd_capture_start(uint32_t seconds)
{
    uint64_t f;
    uint32_t want = seconds * SND_RATE;

    if (!g_cap) g_cap = (int16_t *)kalloc(want * 2 * sizeof(int16_t));
    if (!g_cap) g_cap = (int16_t *)kalloc_low(want * 2 * sizeof(int16_t));
    if (!g_cap)
        kprintf("snd: no %u bytes for a recording of the mix\n",
                want * 2 * (uint32_t)sizeof(int16_t));
    f = irq_save();
    g_capn = 0;
    g_capmax = g_cap ? want : 0;
    irq_restore(f);
}

void snd_capture_write(const char *path)
{
    struct vfs_file *fp;
    uint8_t h[44];
    uint32_t n;
    uint64_t f;

    f = irq_save();
    n = g_capn;
    g_capmax = 0;                       /* stop filling */
    irq_restore(f);
    if (!g_cap || !n) return;
    riff_wave_header(h, SND_RATE, 2, n * 4);
    if (vfs_create(path, &fp) != 0) {
        kprintf("snd: could not write %s\n", path);
        return;
    }
    vfs_write(fp, h, 44);
    vfs_write(fp, g_cap, n * 4);
    vfs_close(fp);
    kprintf("snd: %u ms of the mix written to %s\n", n * 1000 / SND_RATE, path);
}

void snd_fill_period(int16_t *out, uint32_t frames)
{
    uint32_t i;
    int n;

    for (i = 0; i < frames * 2; i++) out[i] = 0;

    for (n = 0; n < SND_STREAMS; n++) {
        struct snd_stream *s = &g_streams[n];
        uint32_t f;

        if (!s->in_use || !s->ring) continue;

        if (s->cushion) {
            uint32_t used = ring_used(s);
            if (s->priming && used < s->cushion) {
                for (f = 0; f < frames; f++) {
                    out[f * 2]     = clip(out[f * 2] + s->last_l);
                    out[f * 2 + 1] = clip(out[f * 2 + 1] + s->last_r);
                }
                if (s->written) s->dry += frames;
                continue;
            }
            s->priming = 0;
            if (used > 3 * s->cushion) {
                s->dropped += used - s->cushion;
                s->tail = (s->head - s->cushion) & (STREAM_FRAMES - 1);
            }
        }

        for (f = 0; f < frames; f++) {
            uint32_t advance;
            int32_t l, r;

            if (!ring_used(s)) {            /* dry: the rest stays silent */
                if (s->written) s->dry += frames - f;
                if (s->cushion) {           /* ... or holds, and waits */
                    s->priming = 1;
                    for (; f < frames; f++) {
                        out[f * 2]     = clip(out[f * 2] + s->last_l);
                        out[f * 2 + 1] = clip(out[f * 2 + 1] + s->last_r);
                    }
                }
                break;
            }
            s->last_l = s->ring[s->tail * 2];
            s->last_r = s->ring[s->tail * 2 + 1];

            l = out[f * 2]     + s->ring[s->tail * 2];
            r = out[f * 2 + 1] + s->ring[s->tail * 2 + 1];
            out[f * 2]     = clip(l);
            out[f * 2 + 1] = clip(r);

            /*
             * Step through the source at the rate ratio. A stream
             * already at SND_RATE advances exactly one frame, which is
             * the case worth being exact about - anything else is
             * resampled and is approximate by construction.
             */
            s->pos += s->step;
            advance = s->pos >> 16;
            s->pos &= 0xFFFF;

            while (advance-- && ring_used(s))
                s->tail = (s->tail + 1) & (STREAM_FRAMES - 1);
        }
    }

    /* the recording, while armed - see snd_capture_start */
    if (g_capn < g_capmax) {
        uint32_t k = frames, j;
        if (k > g_capmax - g_capn) k = g_capmax - g_capn;
        for (j = 0; j < k * 2; j++) g_cap[g_capn * 2 + j] = out[j];
        g_capn += k;
    }
}

/* ------------------------------------------------------------------ */

/*
 * A tone, and then a check that the hardware consumed it.
 *
 * There is no way to verify a sound from inside the machine, so this
 * does not try. What it can prove is that the card is really playing:
 * the driver reports which period it is on, and that number moving is
 * DMA actually happening rather than a driver that programmed
 * everything correctly and left the card idle. A tone nobody hears that
 * the hardware definitely read is the strongest claim available.
 */
void snd_selftest(void)
{
    struct snd_stream *s;
    int16_t tone[SND_PERIOD * 2];
    uint32_t first, now, i, refills, now_refills;
    int spins;

    if (!g_driver) {
        /* Said out loud. A check that skips silently reads exactly like
           a check that passed. */
        kprintf("snd: no sound card, playback check skipped\n");
        return;
    }

    s = snd_open(SND_RATE, 2);
    if (!s) { kprintf("snd: could not open a stream, FAILED\n"); return; }

    /*
     * 440 Hz as a square wave, because a sine needs a table or a
     * library and the point here is the transport rather than the
     * waveform. Quiet: a quarter of full scale.
     */
    for (i = 0; i < SND_PERIOD; i++) {
        int16_t v = ((i / (SND_RATE / 440 / 2)) & 1) ? 8000 : -8000;

        tone[i * 2] = v;
        tone[i * 2 + 1] = v;
    }

    for (i = 0; i < SND_PERIODS; i++)
        snd_write(s, tone, SND_PERIOD);

    first = g_driver->position();
    refills = g_driver->refills();

    /*
     * A period is about 21 milliseconds, so a hundred ticks covers
     * several. Both things have to move: the card's own index, which
     * says DMA is running, and the refill count, which says the
     * interrupt is arriving and the ring is being kept alive. A card
     * handed thirty-two buffers will play all of them exactly once with
     * no interrupt handler at all, and stop - so the position alone
     * would have passed a driver whose interrupt line was still masked.
     * That is not a hypothetical: it is what happened.
     */
    for (spins = 0; spins < 100; spins++) {
        thread_sleep(1);
        if (g_driver->position() != first &&
            g_driver->refills() != refills) break;
    }

    now = g_driver->position();
    now_refills = g_driver->refills();
    snd_close(s);

    if (now != first && now_refills != refills)
        /* The position is the driver's own unit - a descriptor index on
           AC'97, a byte offset on HD Audio - so it is printed as it is
           rather than interpreted. */
        kprintf("snd: selftest OK, position %u -> %u and %u refilled\n",
                first, now, now_refills - refills);
    else
        kprintf("snd: position %u->%u, refills %u->%u, FAILED\n",
                first, now, refills, now_refills);
}
