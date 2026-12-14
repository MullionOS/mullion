/*
 * mci.c - the Media Control Interface, milestone 16.29.
 *
 * **MCI IS A DISPATCHER AND ITS DRIVERS WERE FILES.** `MCIWAVE.DRV`
 * implemented `waveaudio`, `MCISEQ.DRV` implemented `sequencer` and
 * `MCICDA.DRV` implemented `cdaudio`, and MMSYSTEM's job was to work
 * out which of them a command was for and hand it over. So exposing
 * `mciSendCommand` resolves nothing on its own: the command would be
 * routed to a file decision 9 keeps out of this distribution.
 *
 * **SO WE ARE THE DRIVER.** That is the answer the DOS section already
 * records for a DOS extender - be the extender rather than run theirs -
 * and the one 16.19 took for `LoadLibrary`, where a handle names a
 * module this kernel provides rather than a file it could never have.
 * `waveaudio` is answered here, over the device 16.28 built.
 *
 * What that costs is bounded, and it was measured before it was
 * started rather than taken from the SDK's full list: MPLAYER.EXE's
 * own call sites push eleven distinct messages, and its entire use of
 * the STRING interface is one template - `status <alias> mode` - with a
 * sentinel where the alias goes.
 */

#include "task.h"
#include "timer.h"
#include "mci.h"
#include "kalloc.h"
#include "snd.h"
#include "thread.h"
#include "mmsys.h"
#include "profile.h"
#include "riff.h"
#include "mciavi.h"
#include "seq.h"
#include "midi.h"
#include "serial.h"
#include "user.h"
#include "vfs.h"
#include "win16.h"
#include "win16kernel.h"
#include "win16seg.h"

#define MCI_DEVS      4
#define MCI_ALIAS_MAX 32
#define MCI_PATH_MAX  128

/*
 * **THE WHOLE `data` CHUNK IS READ AT OPEN**, and the cap is what makes
 * that defensible rather than lazy. The alternative is a streaming
 * state machine whose only benefit is files nobody here has: the four
 * WAVs the distribution ships are between five and sixteen kilobytes,
 * and "The hardware this has to run on" puts the memory floor at four
 * gigabytes. Sixteen megabytes is about twelve minutes of the
 * distribution's own format and about ninety seconds of CD-quality
 * stereo, and a file past it is refused by name rather than truncated -
 * because a truncation is a recording that plays and stops.
 */
#define MCI_MAX_DATA  (16u * 1024u * 1024u)

struct mci_dev {
    int      used;
    int      owner;             /* opened while a 16-bit task ran      */

    char     alias[MCI_ALIAS_MAX];
    char     file[MCI_PATH_MAX];
    WORD     devtype;

    struct riff_wave fmt;
    uint8_t *data;              /* the samples, in kernel memory       */
    uint32_t len;

    WORD     wave;              /* the waveOut device, 0 when silent   */
    uint32_t written;           /* bytes handed to it for this play    */
    uint32_t base;              /* where in `data` that play started   */

    uint32_t pos;               /* the current position, in bytes      */
    DWORD    time_format;
    int      mode;

    DWORD    notify;            /* the window MCI_NOTIFY named         */

    /*
     * **A SEQUENCER COUNTS IN MILLISECONDS AND NOTHING ELSE** (milestone
     * 29): its `len` and `pos` are milliseconds, the conversions below
     * are the identity for it, and its events are here rather than in
     * `data`. `to` is where the current play stops, for a resume.
     */
    struct seq seq;
    uint32_t to;

    /* An AVIVideo device's picture (milestone 32): its sound is `data`,
       played as waveaudio's is, and this is the rest. See mciavi.h. */
    struct mci_video *vid;
};

/* The window an MCI_OPEN named with MCI_DGV_OPEN_PARENT, for the one
   open it was named for. */
static DWORD g_open_parent;

static struct mci_dev g_dev[MCI_DEVS];

/* ------------------------------------------------------------------ */
/* Small string work, because there is no libc down here.             */
/* ------------------------------------------------------------------ */

static int lower(int c)
{
    return (c >= 'A' && c <= 'Z') ? c + 32 : c;
}

static int ieq(const char *a, const char *b)
{
    if (!a || !b) return 0;
    while (*a && *b) {
        if (lower((unsigned char)*a) != lower((unsigned char)*b)) return 0;
        a++; b++;
    }
    return *a == 0 && *b == 0;
}

static void copy_str(char *dst, const char *src, int max)
{
    int i = 0;

    if (max <= 0) return;
    while (src && src[i] && i < max - 1) { dst[i] = src[i]; i++; }
    dst[i] = 0;
}

static int str_len(const char *s)
{
    int n = 0;

    while (s && s[n]) n++;
    return n;
}

/* Decimal, unsigned, and a refusal rather than a zero for anything that
   is not a number: MCIERR_BAD_INTEGER is a documented answer and a
   silent zero is a seek to the start. */
static int parse_uint(const char *s, uint32_t *out)
{
    uint32_t v = 0;
    int n = 0;

    if (!s || !*s) return 0;
    while (*s >= '0' && *s <= '9') {
        v = v * 10 + (uint32_t)(*s - '0');
        s++; n++;
    }
    if (*s || !n) return 0;
    *out = v;
    return 1;
}

/* ------------------------------------------------------------------ */
/* Devices                                                            */
/* ------------------------------------------------------------------ */

static struct mci_dev *dev_of(WORD id)
{
    unsigned i = (unsigned)id;

    if (i < 1 || i > MCI_DEVS) return 0;
    return g_dev[i - 1].used ? &g_dev[i - 1] : 0;
}

static WORD id_of(struct mci_dev *d)
{
    return (WORD)((d - g_dev) + 1);
}

static struct mci_dev *dev_by_name(const char *name)
{
    int i;

    if (!name || !*name) return 0;
    for (i = 0; i < MCI_DEVS; i++)
        if (g_dev[i].used && ieq(g_dev[i].alias, name)) return &g_dev[i];
    return 0;
}


/* ------------------------------------------------------------------ */
/* Time                                                               */
/*                                                                    */
/* **MILLISECONDS IS THE DEFAULT AND IT IS NOT OPTIONAL HERE.**       */
/* MPLAYER carries the sentence "Media Player cannot play this device */
/* because the device does not support milliseconds or frames", which */
/* is what it says about a device whose time format it cannot use - so */
/* a waveaudio device that answered only in bytes would load, open,    */
/* and refuse to play with a message about the device rather than      */
/* about us.                                                          */
/* ------------------------------------------------------------------ */

static uint32_t bytes_per_sec(const struct mci_dev *d)
{
    uint32_t n = d->fmt.rate * d->fmt.align;

    return n ? n : 1;
}

static uint32_t to_bytes(const struct mci_dev *d, uint32_t v)
{
    if (d->devtype == MCI_DEVTYPE_SEQUENCER) return v;
    switch (d->time_format) {
    case MCI_FORMAT_BYTES:   return v;
    case MCI_FORMAT_SAMPLES: return v * d->fmt.align;
    case MCI_FORMAT_FRAMES: {
        /*
         * **A FRAME STARTS AT THE FIRST BYTE AT OR AFTER ITS TIME**,
         * rounded UP: at 11025 Hz and ten a second a frame is 1102.5
         * bytes, and truncating both ways made frame 1 come back as
         * frame 0 - a seek landing a frame early, and showing it.
         */
        uint64_t b = ((uint64_t)v * mciavi_usec(d->vid) * bytes_per_sec(d)
                      + 999999u) / 1000000u;

        if (d->fmt.align && b % d->fmt.align)
            b += d->fmt.align - b % d->fmt.align;
        if (b > d->len) b = d->len;
        return (uint32_t)b;
    }
    default:
        return (uint32_t)(((uint64_t)v * bytes_per_sec(d)) / 1000u);
    }
}

static uint32_t from_bytes(const struct mci_dev *d, uint32_t v)
{
    if (d->devtype == MCI_DEVTYPE_SEQUENCER) return v;
    switch (d->time_format) {
    case MCI_FORMAT_BYTES:   return v;
    case MCI_FORMAT_SAMPLES: return d->fmt.align ? v / d->fmt.align : v;
    case MCI_FORMAT_FRAMES:
        return (uint32_t)((uint64_t)v * 1000000u
                          / ((uint64_t)bytes_per_sec(d) * mciavi_usec(d->vid)));
    default:
        return (uint32_t)(((uint64_t)v * 1000u) / bytes_per_sec(d));
    }
}

/* ------------------------------------------------------------------ */
/* Which device plays a file                                          */
/*                                                                    */
/* **MPLAYER DOES NOT KNOW, IT LOOKS IT UP.** Its own strings name     */
/* `[MCI Extensions]` in WIN.INI, which maps an extension to a device  */
/* type - so the answer to "what plays a .WAV" lives on the disk       */
/* rather than in the binary, exactly as CONTROL.EXE's applets and     */
/* WINHELP's own file did. `mkdisk.sh` writes the section, and it names */
/* the one device this kernel actually provides and nothing else.      */
/* ------------------------------------------------------------------ */

static const char *ext_of(const char *path)
{
    const char *dot = 0;

    while (path && *path) {
        if (*path == '.') dot = path + 1;
        else if (*path == '\\' || *path == '/') dot = 0;
        path++;
    }
    return dot;
}

static WORD type_from_name(const char *type)
{
    if (ieq(type, "waveaudio")) return MCI_DEVTYPE_WAVEFORM_AUDIO;
    if (ieq(type, "sequencer")) return MCI_DEVTYPE_SEQUENCER;
    if (ieq(type, "avivideo"))  return MCI_DEVTYPE_DIGITAL_VIDEO;
    return 0;
}

static WORD type_for_file(const char *path)
{
    const char *ext = ext_of(path);
    char got[32];

    if (!ext || !*ext) return 0;
    if (profile_get(w16_win_ini(), "MCI Extensions", ext, "",
                    got, sizeof(got)) <= 0)
        return 0;
    return type_from_name(got);
}

/* ------------------------------------------------------------------ */
/* Opening an element                                                 */
/* ------------------------------------------------------------------ */

static DWORD load_file(struct mci_dev *d, const char *path)
{
    struct vfs_file *f = 0;
    uint8_t *img;
    uint32_t size;
    int err;

    if (vfs_open(path, &f) != 0 || !f) return MCIERR_FILE_NOT_FOUND;

    size = f->size;
    if (size < 12 || size > MCI_MAX_DATA) {
        vfs_close(f);
        kprintf("mci: \"%s\" is %u bytes, which is not a file this "
                "device will read\n", path, size);
        return (size < 12) ? MCIERR_INVALID_FILE : MCIERR_OUT_OF_MEMORY;
    }

    img = (uint8_t *)kalloc(size);
    if (!img) { vfs_close(f); return MCIERR_OUT_OF_MEMORY; }

    if (vfs_read(f, img, size) != (int)size) {
        vfs_close(f);
        kfree(img);
        return MCIERR_FILE_READ;
    }
    vfs_close(f);

    if (d->devtype == MCI_DEVTYPE_DIGITAL_VIDEO) {
        uint8_t *pcm = 0;
        uint32_t plen = 0;
        DWORD r = mciavi_load(img, size, path, g_open_parent, &d->vid,
                              &d->fmt, &pcm, &plen);

        if (r) { kfree(img); return r; }
        d->data = pcm;              /* data_off is nought: freed as is */
        d->len = plen;
        return 0;
    }

    if (d->devtype == MCI_DEVTYPE_SEQUENCER) {
        err = seq_parse(img, size, &d->seq);
        kfree(img);
        if (err != SEQ_OK) {
            kprintf("mci: \"%s\" is %s\n", path, seq_error(err));
            return err == SEQ_NOMEM ? MCIERR_OUT_OF_MEMORY : MCIERR_INVALID_FILE;
        }
        d->data = 0;
        d->len = d->seq.len_ms;
        return 0;
    }

    err = riff_wave_parse(img, size, &d->fmt);
    if (err != RIFF_OK) {
        kprintf("mci: \"%s\" is %s\n", path, riff_error(err));
        kfree(img);
        return MCIERR_INVALID_FILE;
    }

    /*
     * **THE IMAGE IS KEPT AND THE SAMPLES POINT INTO IT.** Copying the
     * data chunk out would double the memory for the length of the
     * play, and the header is a few dozen bytes of the same
     * allocation - so what is freed at close is one block rather than
     * two, and `data` is simply an offset into it.
     */
    /*
     * **A COMPRESSED FILE IS DECODED HERE, ONCE**, to the 16-bit PCM the
     * waveform device plays, and the image is let go of: everything
     * after open - positions, lengths, seeks - then reads as PCM, which
     * is what a codec under MCIWAVE.DRV handed on too.
     */
    if (d->fmt.format == RIFF_MS_ADPCM) {
        uint32_t n = riff_adpcm_samples(&d->fmt);
        int16_t *pcm = n ? (int16_t *)kalloc(n * 2) : 0;

        if (!pcm) {
            kfree(img);
            return MCIERR_OUT_OF_MEMORY;
        }
        n = riff_adpcm_decode(img, &d->fmt, pcm, n);
        kfree(img);
        d->fmt.format = RIFF_PCM;
        d->fmt.bits = 16;
        d->fmt.align = (uint16_t)(2 * d->fmt.channels);
        d->fmt.avg_bytes = d->fmt.rate * d->fmt.align;
        d->fmt.data_off = 0;
        d->fmt.data_len = n * 2;
        kprintf("mci: \"%s\" is Microsoft ADPCM, %u samples decoded\n",
                path, n);
        d->data = (uint8_t *)pcm;
        d->len = n * 2;
        return 0;
    }

    d->data = img + d->fmt.data_off;
    d->len  = d->fmt.data_len;
    return 0;
}

static void stop_playing(struct mci_dev *d)
{
    if (d->devtype == MCI_DEVTYPE_SEQUENCER) {
        if (d->mode == MCI_MODE_PLAY) {
            d->pos = seq_position(&d->seq);
            seq_stop(&d->seq);
        }
        if (d->mode == MCI_MODE_PLAY || d->mode == MCI_MODE_PAUSE)
            d->mode = MCI_MODE_STOP;
        return;
    }
    if (!d->wave) return;

    /* Where it actually got to, before the queue is thrown away. */
    d->pos = d->base + wave_position(d->wave);
    if (d->pos > d->len) d->pos = d->len;

    W16WaveOutReset(d->wave);
    W16WaveOutClose(d->wave);
    d->wave = 0;
    d->written = 0;
    if (d->mode == MCI_MODE_PLAY || d->mode == MCI_MODE_PAUSE)
        d->mode = MCI_MODE_STOP;
}

static void release(struct mci_dev *d)
{
    uint8_t *img;

    stop_playing(d);
    if (d->devtype == MCI_DEVTYPE_SEQUENCER) seq_free(&d->seq);

    /* The allocation is the file image; `data` points into it. */
    img = d->data ? d->data - d->fmt.data_off : 0;
    if (img) kfree(img);
    if (d->vid) { mciavi_free(d->vid); d->vid = 0; }

    d->used = 0;
    d->data = 0;
    d->len  = 0;
}

/* ------------------------------------------------------------------ */
/* The commands                                                       */
/* ------------------------------------------------------------------ */

/*
 * **ONE IMPLEMENTATION OF WHAT AN OPEN MEANS**, with the far-pointer
 * conversion outside it. The string interface builds a request out of
 * flat pointers and the command interface out of far ones, and a
 * second copy of the device lookup, the extension rule and the load is
 * the drift 16.26 found when `missing_of` had two - so both go through
 * here.
 */
static DWORD open_element(const char *elem, const char *type,
                          const char *alias, WORD *out_id)
{
    struct mci_dev *d = 0;
    DWORD err;
    int i;

    /*
     * **A DEVICE MAY BE OPENED WITH NO ELEMENT, BY ITS TYPE**, to be asked
     * about rather than played: "open waveaudio". MPLAYER.EXE does that
     * for every line of SYSTEM.INI's [mci] whenever that section changes,
     * and writes what GETDEVCAPS answered into its own [Devices] - so a
     * refusal here made it record every device as "0," and offer none.
     * With no type either, there is nothing to open.
     */
    if (!elem) elem = "";
    if (!*elem && !type) return MCIERR_FILENAME_REQUIRED;

    /*
     * A type the caller did not name is looked up from the element's
     * extension, which is the ordinary case: a program opens
     * "C:\SOUND.WAV" and WIN.INI says what plays one.
     */
    WORD want = type ? type_from_name(type) : type_for_file(elem);

    {

        if (!want) {
            if (type) {
                kprintf("mci: no device of type \"%s\"\n", type);
                return MCIERR_DEVICE_NOT_INSTALLED;
            }
            kprintf("mci: nothing in [MCI Extensions] plays \"%s\"\n",
                    elem);
            return MCIERR_DEVICE_TYPE_REQUIRED;
        }
        if (want == MCI_DEVTYPE_SEQUENCER && !W16MidiOutGetNumDevs()) {
            kprintf("mci: a sequencer needs a sound card, and there is none\n");
            return MCIERR_DEVICE_NOT_INSTALLED;
        }
        if (want != MCI_DEVTYPE_WAVEFORM_AUDIO && want != MCI_DEVTYPE_SEQUENCER
            && want != MCI_DEVTYPE_DIGITAL_VIDEO) {
            /* The type is one MCI defines and this kernel has no driver
               for, which is a different answer from "no such type". */
            kprintf("mci: device type %u has no driver here\n",
                    (unsigned)want);
            return MCIERR_DEVICE_NOT_INSTALLED;
        }
    }

    if (alias && *alias && dev_by_name(alias)) return MCIERR_DUPLICATE_ALIAS;

    for (i = 0; i < MCI_DEVS; i++)
        if (!g_dev[i].used) { d = &g_dev[i]; break; }

    if (!d) {
        kprintf("mci: %d devices open, no room for another\n", MCI_DEVS);
        return MCIERR_OUT_OF_MEMORY;
    }

    d->used = 1;
    d->owner = task_cur();
    d->wave = 0;
    d->written = d->base = d->pos = 0;
    d->notify = 0;
    d->devtype = MCI_DEVTYPE_WAVEFORM_AUDIO;
    d->time_format = MCI_FORMAT_MILLISECONDS;
    d->mode = MCI_MODE_STOP;
    d->data = 0;
    d->devtype = want;
    {
        uint8_t *z = (uint8_t *)&d->fmt;
        uint32_t k;
        for (k = 0; k < sizeof d->fmt; k++) z[k] = 0;
    }
    d->seq.ev = 0;
    d->seq.n = 0;
    d->to = 0;
    d->vid = 0;
    /* A video device counts in frames unless it is told otherwise, which
       is MCIAVI's default and what a program asking for a length gets. */
    if (want == MCI_DEVTYPE_DIGITAL_VIDEO) d->time_format = MCI_FORMAT_FRAMES;
    copy_str(d->file, elem, MCI_PATH_MAX);

    /*
     * **THE ALIAS DEFAULTS TO THE ELEMENT NAME**, which is what makes
     * the string interface usable at all: `status c:\ding.wav mode` has
     * to find the device that `open c:\ding.wav` produced.
     */
    copy_str(d->alias, (alias && *alias) ? alias : elem, MCI_ALIAS_MAX);

    err = *elem ? load_file(d, elem) : 0;
    if (err) { d->used = 0; return err; }
    if (!*elem) {
        d->len = 0;
        copy_str(d->alias, (alias && *alias) ? alias : type, MCI_ALIAS_MAX);
        if (out_id) *out_id = id_of(d);
        kprintf("mci: device %u open, a %s with no element\n",
                (unsigned)id_of(d), type);
        return 0;
    }

    if (out_id) *out_id = id_of(d);

    if (d->devtype == MCI_DEVTYPE_DIGITAL_VIDEO)
        kprintf("mci: device %u open, \"%s\" as \"%s\", a film of %u "
                "frames\n", (unsigned)id_of(d), d->file, d->alias,
                mciavi_frames(d->vid));
    else if (d->devtype == MCI_DEVTYPE_SEQUENCER)
        kprintf("mci: device %u open, \"%s\" as \"%s\", a sequence of %u "
                "events in %u tracks, %u ms\n", (unsigned)id_of(d), d->file,
                d->alias, d->seq.n, (unsigned)d->seq.tracks, d->len);
    else
    kprintf("mci: device %u open, \"%s\" as \"%s\", %u Hz %u ch %u bit, "
            "%u bytes\n",
            (unsigned)id_of(d), d->file, d->alias,
            d->fmt.rate, (unsigned)d->fmt.channels,
            (unsigned)d->fmt.bits, d->len);
    return 0;
}

static DWORD do_open(DWORD flags, struct mci_open16 *p)
{
    const char *type  = 0;
    const char *elem  = 0;
    const char *alias = 0;
    WORD id = 0;
    DWORD err;

    if (!p) return MCIERR_NULL_PARAMETER_BLOCK;

    if (flags & MCI_OPEN_TYPE) {
        /*
         * **MCI_OPEN_TYPE_ID MEANS THE SAME FIELD IS A NUMBER.** A
         * device type may be named or may be one of the MCI_DEVTYPE_
         * constants squeezed into the pointer, and the two are told
         * apart by the flag and by nothing else - which is the same
         * shape as LoadIcon's second argument in 16.27.
         */
        if (flags & MCI_OPEN_TYPE_ID) {
            WORD t = (WORD)(p->lpstrDeviceType & 0xFFFF);

            if (t == MCI_DEVTYPE_SEQUENCER) type = "sequencer";
            else if (t == MCI_DEVTYPE_WAVEFORM_AUDIO) type = "waveaudio";
            else if (t == MCI_DEVTYPE_DIGITAL_VIDEO) type = "avivideo";
            else return MCIERR_DEVICE_NOT_INSTALLED;
        } else {
            type = (const char *)w16_ptr(p->lpstrDeviceType);
        }
    }

    if (flags & MCI_OPEN_ELEMENT) {
        if (flags & MCI_OPEN_ELEMENT_ID) return MCIERR_UNSUPPORTED_FUNCTION;
        elem = (const char *)w16_ptr(p->lpstrElementName);
    }
    if (flags & MCI_OPEN_ALIAS)
        alias = (const char *)w16_ptr(p->lpstrAlias);

    g_open_parent = (flags & MCI_DGV_OPEN_PARENT)
                    ? ((struct mci_dgv_open16 *)p)->hWndParent : 0;
    err = open_element(elem, type, alias, &id);
    g_open_parent = 0;
    if (err) return err;

    p->wDeviceID = id;
    return 0;
}

static DWORD do_play(struct mci_dev *d, DWORD flags, struct mci_play16 *p)
{
    uint32_t from, to;

    if (!d->len) return MCIERR_DEVICE_NOT_READY;

    from = d->pos;
    to   = d->len;

    if (flags & MCI_FROM) {
        if (!p) return MCIERR_NULL_PARAMETER_BLOCK;
        from = to_bytes(d, p->dwFrom);
    }
    if (flags & MCI_TO) {
        if (!p) return MCIERR_NULL_PARAMETER_BLOCK;
        to = to_bytes(d, p->dwTo);
    }

    if (from > d->len || to > d->len || to < from) return MCIERR_OUTOFRANGE;

    if (d->devtype == MCI_DEVTYPE_SEQUENCER) {
        if (d->mode == MCI_MODE_PLAY && d->notify) {
            PostMessage((HWND)(WORD)d->notify, MM_MCINOTIFY,
                        (WPARAM)MCI_NOTIFY_SUPERSEDED, (LPARAM)id_of(d));
            d->notify = 0;
        }
        stop_playing(d);
        d->pos = from;
        if (to == from) { d->mode = MCI_MODE_STOP; return 0; }
        if (!seq_play(&d->seq, from, to)) {
            kprintf("mci: the MIDI synthesiser is a program's just now\n");
            return MCIERR_DEVICE_NOT_READY;
        }
        d->to = to;
        d->mode = MCI_MODE_PLAY;
        if (flags & MCI_NOTIFY) d->notify = p ? p->dwCallback : 0;
        return 0;
    }

    /*
     * **A PLAY WHILE PLAYING SUPERSEDES THE LAST ONE**, which is what
     * MCI_NOTIFY_SUPERSEDED exists to tell the window that asked about
     * the first. Stopping first rather than queueing is what a program
     * driving a transport bar expects: pressing Play twice does not
     * play it twice.
     */
    if (d->wave) {
        if (d->notify) {
            PostMessage((HWND)(WORD)d->notify, MM_MCINOTIFY,
                        (WPARAM)MCI_NOTIFY_SUPERSEDED,
                        (LPARAM)id_of(d));
            d->notify = 0;
        }
        stop_playing(d);
    }

    /* Align down to a frame, or the first sample of the play is half of
       one and everything after it is out of phase. */
    if (d->fmt.align) {
        from -= from % d->fmt.align;
        to   -= to   % d->fmt.align;
    }

    d->pos = from;
    if (to == from) {
        d->mode = MCI_MODE_STOP;
        return 0;
    }

    d->wave = wave_open_native(d->fmt.rate, d->fmt.channels, d->fmt.bits);
    if (!d->wave) return MCIERR_DEVICE_NOT_READY;

    if (!wave_write_native(d->wave, d->data + from, to - from)) {
        W16WaveOutClose(d->wave);
        d->wave = 0;
        return MCIERR_INTERNAL;
    }

    d->base    = from;
    d->written = to - from;
    d->mode    = MCI_MODE_PLAY;
    if (d->vid) mciavi_started(d->vid);

    if (flags & MCI_NOTIFY)
        d->notify = p ? p->dwCallback : 0;

    return 0;
}

static DWORD do_status(struct mci_dev *d, DWORD flags,
                       struct mci_status16 *p)
{
    uint32_t v;

    if (!p) return MCIERR_NULL_PARAMETER_BLOCK;
    if (!(flags & MCI_STATUS_ITEM)) return MCIERR_MISSING_PARAMETER;

    /*
     * **A SEQUENCER'S ITEMS SHARE THEIR NUMBERS WITH A WAVE DEVICE'S**,
     * so they are asked first and only of a sequencer. The port is the
     * MIDI mapper, which is the one output midi.c answers to by that
     * name; SimCity 2000 asks it of every tune and closes the device
     * unplayed on any other answer, so its music had never played. The
     * tempo is the file's opening one - beats a minute, or frames a
     * second for SMPTE time - not the one in force at the position.
     */
    if (d->devtype == MCI_DEVTYPE_SEQUENCER) switch (p->dwItem) {
    case MCI_SEQ_STATUS_PORT:   p->dwReturn = MCI_SEQ_MAPPER; return 0;
    case MCI_SEQ_STATUS_SLAVE:  p->dwReturn = MCI_SEQ_FILE; return 0;
    case MCI_SEQ_STATUS_MASTER: p->dwReturn = MCI_SEQ_NONE; return 0;
    case MCI_SEQ_STATUS_OFFSET: p->dwReturn = 0; return 0;
    case MCI_SEQ_STATUS_DIVTYPE: {
        int fps = d->seq.div < 0 ? -(d->seq.div >> 8) : 0;

        p->dwReturn = fps == 24 ? MCI_SEQ_DIV_SMPTE_24
                    : fps == 25 ? MCI_SEQ_DIV_SMPTE_25
                    : fps == 29 ? MCI_SEQ_DIV_SMPTE_30DROP
                    : fps == 30 ? MCI_SEQ_DIV_SMPTE_30 : MCI_SEQ_DIV_PPQN;
        return 0;
    }
    case MCI_SEQ_STATUS_TEMPO:
        p->dwReturn = d->seq.div < 0 ? (DWORD)-(d->seq.div >> 8)
                    : (60000000u + d->seq.tempo / 2) / d->seq.tempo;
        return 0;
    case MCI_WAVE_STATUS_FORMATTAG:
    case MCI_WAVE_STATUS_AVGBYTESPERSEC:
    case MCI_WAVE_STATUS_BLOCKALIGN:
    case MCI_WAVE_STATUS_BITSPERSAMPLE:
        return MCIERR_UNRECOGNIZED_KEYWORD;
    }

    switch (p->dwItem) {
    case MCI_STATUS_MODE:        p->dwReturn = (DWORD)d->mode; return 0;
    case MCI_STATUS_READY:       p->dwReturn = 1; return 0;
    case MCI_STATUS_MEDIA_PRESENT: p->dwReturn = 1; return 0;
    case MCI_STATUS_TIME_FORMAT: p->dwReturn = d->time_format; return 0;
    case MCI_STATUS_NUMBER_OF_TRACKS: p->dwReturn = 1; return 0;
    case MCI_STATUS_CURRENT_TRACK:    p->dwReturn = 1; return 0;

    case MCI_STATUS_LENGTH:
        p->dwReturn = from_bytes(d, d->len);
        return 0;

    case MCI_STATUS_POSITION:
        /*
         * **THE POSITION COMES FROM THE DEVICE WHILE IT IS PLAYING**
         * and from what was remembered when it is not. Asking the wave
         * device is what makes a transport bar move; keeping a copy
         * here and updating it on a tick would be a second answer that
         * lags.
         */
        if (d->devtype == MCI_DEVTYPE_SEQUENCER)
            v = d->mode == MCI_MODE_PLAY ? seq_position(&d->seq) : d->pos;
        else
            v = d->wave ? d->base + wave_position(d->wave) : d->pos;
        if (v > d->len) v = d->len;
        p->dwReturn = from_bytes(d, v);
        return 0;

    /*
     * And the waveform driver's own items, which are in the flag word
     * rather than in the low bits: 0x4000 is what says the question
     * belongs to the driver rather than to MCI.
     */
    case MCI_WAVE_STATUS_FORMATTAG:
        p->dwReturn = d->fmt.format; return 0;
    case MCI_WAVE_STATUS_CHANNELS:
        p->dwReturn = d->fmt.channels; return 0;
    case MCI_WAVE_STATUS_SAMPLESPERSEC:
        p->dwReturn = d->fmt.rate; return 0;
    case MCI_WAVE_STATUS_AVGBYTESPERSEC:
        p->dwReturn = bytes_per_sec(d); return 0;
    case MCI_WAVE_STATUS_BLOCKALIGN:
        p->dwReturn = d->fmt.align; return 0;
    case MCI_WAVE_STATUS_BITSPERSAMPLE:
        p->dwReturn = d->fmt.bits; return 0;
    }

    if (d->vid) switch (p->dwItem) {
    case MCI_DGV_STATUS_HWND:
        p->dwReturn = (DWORD)mciavi_window(d->vid); return 0;
    case MCI_DGV_STATUS_WINDOW_VISIBLE:
        p->dwReturn = IsWindowVisible(mciavi_window(d->vid)) ? 1 : 0;
        return 0;
    case MCI_DGV_STATUS_WINDOW_MINIMIZED:
        p->dwReturn = IsIconic(mciavi_window(d->vid)) ? 1 : 0; return 0;
    case MCI_DGV_STATUS_WINDOW_MAXIMIZED:
        p->dwReturn = 0; return 0;
    case MCI_DGV_STATUS_FRAME_RATE:   /* frames per 1000 seconds */
        p->dwReturn = (DWORD)(1000000000ull / mciavi_usec(d->vid));
        return 0;
    }

    return MCIERR_UNRECOGNIZED_KEYWORD;
}

static DWORD do_getdevcaps(struct mci_dev *d, DWORD flags,
                           struct mci_getdevcaps16 *p)
{
    if (!p) return MCIERR_NULL_PARAMETER_BLOCK;
    if (!(flags & MCI_GETDEVCAPS_ITEM)) return MCIERR_MISSING_PARAMETER;

    switch (p->dwItem) {
    case MCI_GETDEVCAPS_DEVICE_TYPE: p->dwReturn = d->devtype; return 0;
    case MCI_GETDEVCAPS_HAS_AUDIO:   p->dwReturn = 1; return 0;
    case MCI_GETDEVCAPS_HAS_VIDEO:   p->dwReturn = d->vid ? 1 : 0; return 0;
    case MCI_GETDEVCAPS_USES_FILES:  p->dwReturn = 1; return 0;
    case MCI_GETDEVCAPS_COMPOUND_DEVICE: p->dwReturn = 1; return 0;
    case MCI_GETDEVCAPS_CAN_PLAY:    p->dwReturn = 1; return 0;
    case MCI_GETDEVCAPS_CAN_EJECT:   p->dwReturn = 0; return 0;
    case MCI_GETDEVCAPS_CAN_SAVE:    p->dwReturn = 0; return 0;

    /*
     * **CAN_RECORD IS NO, AND THAT IS THE SAME ANSWER `waveIn` GIVES.**
     * `ac97.c` is playback only, so a device that said it could record
     * would put a Record button on a machine with no capture path -
     * which is 16.28's refusal arriving one layer up, where a program
     * can actually see it.
     */
    case MCI_GETDEVCAPS_CAN_RECORD:  p->dwReturn = 0; return 0;

    case MCI_WAVE_GETDEVCAPS_INPUTS:
        p->dwReturn = W16WaveInGetNumDevs();  return 0;
    case MCI_WAVE_GETDEVCAPS_OUTPUTS:
        p->dwReturn = W16WaveOutGetNumDevs(); return 0;
    }

    if (d->devtype == MCI_DEVTYPE_DIGITAL_VIDEO) switch (p->dwItem) {
    case MCI_DGV_GETDEVCAPS_CAN_STRETCH:  p->dwReturn = 1; return 0;
    case MCI_DGV_GETDEVCAPS_MAX_WINDOWS:  p->dwReturn = 1; return 0;
    case MCI_DGV_GETDEVCAPS_CAN_FREEZE:   p->dwReturn = 0; return 0;
    case MCI_DGV_GETDEVCAPS_HAS_STILL:    p->dwReturn = 0; return 0;
    case MCI_DGV_GETDEVCAPS_MAXIMUM_RATE:
    case MCI_DGV_GETDEVCAPS_MINIMUM_RATE: p->dwReturn = 1000; return 0;
    default:                              p->dwReturn = 0; return 0;
    }

    return MCIERR_UNRECOGNIZED_KEYWORD;
}

static DWORD do_set(struct mci_dev *d, DWORD flags, struct mci_set16 *p)
{
    if (flags & MCI_SET_TIME_FORMAT) {
        if (!p) return MCIERR_NULL_PARAMETER_BLOCK;
        if (d->devtype == MCI_DEVTYPE_SEQUENCER
            && p->dwTimeFormat != MCI_FORMAT_MILLISECONDS)
            return MCIERR_BAD_TIME_FORMAT;
        switch (p->dwTimeFormat) {
        case MCI_FORMAT_MILLISECONDS:
        case MCI_FORMAT_BYTES:
        case MCI_FORMAT_SAMPLES:
            d->time_format = p->dwTimeFormat;
            break;
        case MCI_FORMAT_FRAMES:
            if (d->devtype != MCI_DEVTYPE_DIGITAL_VIDEO)
                return MCIERR_BAD_TIME_FORMAT;
            d->time_format = p->dwTimeFormat;
            break;
        default:
            /* A format this device cannot count in is refused rather
               than accepted and ignored: a program that set frames and
               was told yes would seek to somewhere else entirely. */
            return MCIERR_BAD_TIME_FORMAT;
        }
    }

    /* Audio on and off is accepted and has nowhere to go: there is one
       output and the mixer has no per-stream volume, which `dwSupport`
       in 16.28 already says. */
    if (flags & MCI_SET_AUDIO) {
        if (!(flags & (MCI_SET_ON | MCI_SET_OFF)))
            return MCIERR_MISSING_PARAMETER;
    }
    return 0;
}

static DWORD put_string(DWORD lpout, DWORD size, const char *s)
{
    char *out = (char *)w16_ptr(lpout);
    int n, i;

    if (!out || !size) return MCIERR_MISSING_PARAMETER;
    n = str_len(s);
    if ((DWORD)n + 1 > size) return MCIERR_PARAM_OVERFLOW;
    for (i = 0; i < n; i++) out[i] = s[i];
    out[n] = 0;
    return 0;
}

static DWORD do_info(struct mci_dev *d, DWORD flags, struct mci_info16 *p)
{
    if (!p) return MCIERR_NULL_PARAMETER_BLOCK;

    if (flags & MCI_INFO_FILE)
        return put_string(p->lpstrReturn, p->dwRetSize, d->file);
    if (flags & MCI_INFO_PRODUCT)
        return put_string(p->lpstrReturn, p->dwRetSize,
                          d->devtype == MCI_DEVTYPE_SEQUENCER
                          ? "Mullion MIDI Sequencer"
                          : d->devtype == MCI_DEVTYPE_DIGITAL_VIDEO
                          ? "Mullion Video" : "Mullion Waveform Audio");
    return MCIERR_MISSING_PARAMETER;
}

static DWORD do_sysinfo(DWORD flags, struct mci_sysinfo16 *p)
{
    int i, n = 0;

    if (!p) return MCIERR_NULL_PARAMETER_BLOCK;

    /*
     * **SYSINFO IS ASKED OF THE SYSTEM RATHER THAN OF A DEVICE**, which
     * is why it takes a device TYPE instead of an id - and why it is
     * the one command here that a caller sends to MCI_ALL_DEVICE_ID.
     */
    if (flags & MCI_SYSINFO_QUANTITY) {
        if (flags & MCI_SYSINFO_OPEN) {
            for (i = 0; i < MCI_DEVS; i++)
                if (g_dev[i].used
                    && (p->wDeviceType == 0
                        || p->wDeviceType == MCI_ALL_DEVICE_ID
                        || p->wDeviceType == g_dev[i].devtype))
                    n++;
        } else {
            /* How many are INSTALLED: waveaudio, and the sequencer
               where there is a card for it (milestone 29). */
            int seq = W16MidiOutGetNumDevs() ? 1 : 0;

            if (p->wDeviceType == 0 || p->wDeviceType == MCI_ALL_DEVICE_ID)
                n = 2 + seq;
            else if (p->wDeviceType == MCI_DEVTYPE_WAVEFORM_AUDIO) n = 1;
            else if (p->wDeviceType == MCI_DEVTYPE_SEQUENCER) n = seq;
            else if (p->wDeviceType == MCI_DEVTYPE_DIGITAL_VIDEO) n = 1;
            else n = 0;
        }
        p->dwNumber = (DWORD)n;
        return 0;
    }

    if (flags & (MCI_SYSINFO_NAME | MCI_SYSINFO_INSTALLNAME)) {
        /* dwNumber is ONE-BASED, which is the thing about this call
           that a caller counting from zero gets wrong at the first
           device rather than at the last. */
        if (flags & MCI_SYSINFO_OPEN) {
            uint32_t want = p->dwNumber;

            for (i = 0; i < MCI_DEVS; i++) {
                if (!g_dev[i].used) continue;
                if (++n == (int)want)
                    return put_string(p->lpstrReturn, p->dwRetSize,
                                      g_dev[i].alias);
            }
            return MCIERR_OUTOFRANGE;
        }
        if (p->wDeviceType == MCI_DEVTYPE_SEQUENCER) {
            if (p->dwNumber != 1 || !W16MidiOutGetNumDevs())
                return MCIERR_OUTOFRANGE;
            return put_string(p->lpstrReturn, p->dwRetSize, "sequencer");
        }
        if (p->wDeviceType == MCI_DEVTYPE_DIGITAL_VIDEO) {
            if (p->dwNumber != 1) return MCIERR_OUTOFRANGE;
            return put_string(p->lpstrReturn, p->dwRetSize, "avivideo");
        }
        if (p->wDeviceType == MCI_DEVTYPE_WAVEFORM_AUDIO) {
            if (p->dwNumber != 1) return MCIERR_OUTOFRANGE;
            return put_string(p->lpstrReturn, p->dwRetSize, "waveaudio");
        }
        /* All of them, in [mci]'s order: waveaudio, the sequencer where
           there is a card for it, and avivideo. */
        {
            const char *names[3];
            int k = 0;

            names[k++] = "waveaudio";
            if (W16MidiOutGetNumDevs()) names[k++] = "sequencer";
            names[k++] = "avivideo";
            if (p->dwNumber < 1 || p->dwNumber > (DWORD)k)
                return MCIERR_OUTOFRANGE;
            return put_string(p->lpstrReturn, p->dwRetSize,
                              names[p->dwNumber - 1]);
        }
    }

    return MCIERR_MISSING_PARAMETER;
}

/* ------------------------------------------------------------------ */
/* The dispatcher                                                     */
/* ------------------------------------------------------------------ */

/*
 * **A REFUSAL IS NAMED**, on the terms `sysname.c` set for a system
 * call nobody answered: a program that is told no puts up its own
 * message, and what that message says is about the DEVICE rather than
 * about which command went wrong. Without this line the only evidence
 * of an MCI failure is a message box whose wording is Microsoft's.
 */
/* The digital video commands, with RECTs as left, top, width, height. */
static void rect_in(RECT *r, const struct mci_rect16 *m)
{
    r->left = m->left; r->top = m->top;
    r->right = m->right; r->bottom = m->bottom;
}

static uint32_t cur_frame(struct mci_dev *d)
{
    uint32_t pos = d->wave ? d->base + wave_position(d->wave) : d->pos;
    uint64_t per = (uint64_t)bytes_per_sec(d) * mciavi_usec(d->vid);

    if (pos > d->len) pos = d->len;
    return per ? (uint32_t)((uint64_t)pos * 1000000u / per) : 0;
}

static DWORD do_video(struct mci_dev *d, WORD msg, DWORD flags, void *p)
{
    switch (msg) {
    case MCI_WINDOW: {
        struct mci_dgv_window16 *w = (struct mci_dgv_window16 *)p;

        if (!w) return MCIERR_NULL_PARAMETER_BLOCK;
        if (flags & MCI_DGV_WINDOW_HWND)
            mciavi_set_window(d->vid, (HWND)w->hWnd);
        if (flags & MCI_DGV_WINDOW_STATE)
            mciavi_window_state(d->vid, (int)w->nCmdShow);
        if (flags & MCI_DGV_WINDOW_TEXT)
            mciavi_window_text(d->vid, (const char *)w16_ptr(w->lpstrText));
        return 0;
    }
    case MCI_PUT: {
        struct mci_dgv_rect16 *r = (struct mci_dgv_rect16 *)p;
        RECT rc;

        if (!r) return MCIERR_NULL_PARAMETER_BLOCK;
        if (!(flags & MCI_DGV_RECT)) return MCIERR_MISSING_PARAMETER;
        rect_in(&rc, &r->rc);
        if (flags & MCI_DGV_PUT_SOURCE)
            mciavi_put(d->vid, MCIAVI_SOURCE, &rc);
        if (flags & MCI_DGV_PUT_DESTINATION)
            mciavi_put(d->vid, MCIAVI_DESTINATION, &rc);
        if (flags & MCI_DGV_PUT_WINDOW)
            mciavi_put(d->vid, MCIAVI_WINDOW, &rc);
        return 0;
    }
    case MCI_WHERE: {
        struct mci_dgv_rect16 *r = (struct mci_dgv_rect16 *)p;
        RECT rc;
        int which = (flags & MCI_DGV_WHERE_SOURCE) ? MCIAVI_SOURCE
                  : (flags & MCI_DGV_WHERE_WINDOW) ? MCIAVI_WINDOW
                  : MCIAVI_DESTINATION;

        if (!r) return MCIERR_NULL_PARAMETER_BLOCK;
        mciavi_where(d->vid, which, &rc);
        r->rc.left = (int16_t)rc.left; r->rc.top = (int16_t)rc.top;
        r->rc.right = (int16_t)rc.right; r->rc.bottom = (int16_t)rc.bottom;
        return 0;
    }
    case MCI_UPDATE: {
        struct mci_dgv_update16 *u = (struct mci_dgv_update16 *)p;

        if (!u || !(flags & MCI_DGV_UPDATE_HDC)) return MCIERR_MISSING_PARAMETER;
        if (!d->vid) return MCIERR_DEVICE_NOT_READY;
        mciavi_show(d->vid, cur_frame(d));
        mciavi_paint(d->vid, (HDC)u->hDC);
        return 0;
    }
    case MCI_STEP: {
        struct mci_dgv_step16 *st = (struct mci_dgv_step16 *)p;
        uint32_t by = (flags & MCI_DGV_STEP_FRAMES) && st ? st->dwFrames : 1;
        uint32_t f, save = d->time_format;

        if (!d->vid || !mciavi_frames(d->vid)) return MCIERR_DEVICE_NOT_READY;
        stop_playing(d);
        f = cur_frame(d);
        if (flags & MCI_DGV_STEP_REVERSE) f = f > by ? f - by : 0;
        else f += by;
        if (f >= mciavi_frames(d->vid)) f = mciavi_frames(d->vid) - 1;
        d->time_format = MCI_FORMAT_FRAMES;
        d->pos = to_bytes(d, f);
        d->time_format = save;
        mciavi_show(d->vid, f);
        return 0;
    }
    /* Accepted with nothing to do: there is no palette to realize on a
       65K-colour display, and no per-stream audio or video setting. */
    case MCI_REALIZE:
    case MCI_SETAUDIO:
    case MCI_SETVIDEO:
    case MCI_SIGNAL:
        return 0;
    case MCI_CONFIGURE:
        return MCIERR_UNSUPPORTED_FUNCTION;
    }
    kprintf("mci: video command 0x%04x is not one this device answers\n",
            (unsigned)msg);
    return MCIERR_UNRECOGNIZED_COMMAND;
}

static DWORD said(WORD id, WORD msg, DWORD flags, DWORD err)
{
    if (err)
        kprintf("mci: device %u, command 0x%04x flags 0x%08x refused: "
                "%u\n", (unsigned)id, (unsigned)msg, flags, (unsigned)err);
    return err;
}

static void wait_done(struct mci_dev *d);

/*
 * **ONE DISPATCHER, OVER A FLAT POINTER.** The command interface hands
 * over a far one and the string interface builds its structures on the
 * kernel's own stack, so the conversion is done once at the door and
 * both reach the same handlers - the rule open_element already follows.
 */
static DWORD command(WORD id, WORD msg, DWORD flags, void *p)
{
    struct mci_dev *d;

    if (msg == MCI_OPEN)
        return said(id, msg, flags, do_open(flags, (struct mci_open16 *)p));
    /*
     * **INSTALLNAME OF AN OPEN DEVICE NAMES ITS TYPE**: sent with that
     * device's id rather than MCI_ALL_DEVICE_ID, which is how VfW's
     * Media Player asks what it just opened - "AVIVideo" - to find the
     * line of [mci] and of its own [Devices] that belongs to it.
     */
    if (msg == MCI_SYSINFO && (flags & MCI_SYSINFO_INSTALLNAME)
        && (d = dev_of(id)) != 0) {
        struct mci_sysinfo16 *si = (struct mci_sysinfo16 *)p;

        if (!si) return said(id, msg, flags, MCIERR_NULL_PARAMETER_BLOCK);
        return said(id, msg, flags,
                    put_string(si->lpstrReturn, si->dwRetSize,
                               d->devtype == MCI_DEVTYPE_DIGITAL_VIDEO
                               ? "AVIVideo"
                               : d->devtype == MCI_DEVTYPE_SEQUENCER
                               ? "sequencer" : "waveaudio"));
    }
    if (msg == MCI_SYSINFO)
        return said(id, msg, flags,
                    do_sysinfo(flags, (struct mci_sysinfo16 *)p));

    d = dev_of(id);
    if (!d) return said(id, msg, flags, MCIERR_INVALID_DEVICE_ID);

    /*
     * **MESSAGE 8 IS DRV_QUERYCONFIGURE**, a driver message rather than
     * an MCI command, which mciSendCommand passed through to the driver:
     * VfW's Media Player asks it of every device to decide whether
     * Device - Configure is greyed. Nothing here has a dialog to
     * configure, and nought says so.
     */
    if (msg == 0x0008) return 0;

    switch (msg) {
    case MCI_CLOSE:
        release(d);
        return 0;

    case MCI_PLAY: {
        DWORD err = do_play(d, flags, (struct mci_play16 *)p);

        /* MCI_WAIT: the call returns when the play is over. */
        if (!err && (flags & MCI_WAIT)) wait_done(d);
        return said(id, msg, flags, err);
    }

    case MCI_STOP:
        stop_playing(d);
        return 0;

    case MCI_PAUSE:
        if (d->devtype == MCI_DEVTYPE_SEQUENCER) {
            if (d->mode != MCI_MODE_PLAY) return 0;
            d->pos = seq_position(&d->seq);
            seq_stop(&d->seq);
            d->mode = MCI_MODE_PAUSE;
            return 0;
        }
        if (!d->wave) return 0;
        W16WaveOutPause(d->wave);
        d->mode = MCI_MODE_PAUSE;
        return 0;

    case MCI_RESUME:
        if (d->devtype == MCI_DEVTYPE_SEQUENCER) {
            if (d->mode != MCI_MODE_PAUSE) return 0;
            if (!seq_play(&d->seq, d->pos, d->to))
                return said(id, msg, flags, MCIERR_DEVICE_NOT_READY);
            d->mode = MCI_MODE_PLAY;
            return 0;
        }
        if (!d->wave) return 0;
        W16WaveOutRestart(d->wave);
        d->mode = MCI_MODE_PLAY;
        return 0;

    case MCI_SEEK: {
        struct mci_seek16 *s = (struct mci_seek16 *)p;
        uint32_t to;

        /*
         * **SEEKING STOPS**, which is the documented behaviour and is
         * also the only coherent one here: the samples already handed
         * to the mixer cannot be taken back, so a seek that left the
         * device playing would move the position and not the sound.
         */
        stop_playing(d);

        if (flags & MCI_SEEK_TO_START)    to = 0;
        else if (flags & MCI_SEEK_TO_END) to = d->len;
        else if (flags & MCI_TO) {
            if (!s) return MCIERR_NULL_PARAMETER_BLOCK;
            to = to_bytes(d, s->dwTo);
        } else return MCIERR_MISSING_PARAMETER;

        if (to > d->len) return MCIERR_OUTOFRANGE;
        if (d->fmt.align) to -= to % d->fmt.align;
        d->pos = to;
        return 0;
    }

    case MCI_STATUS:
        return said(id, msg, flags,
                    do_status(d, flags, (struct mci_status16 *)p));

    case MCI_GETDEVCAPS:
        return said(id, msg, flags,
                    do_getdevcaps(d, flags,
                                  (struct mci_getdevcaps16 *)p));

    case MCI_SET:
        return said(id, msg, flags,
                    do_set(d, flags, (struct mci_set16 *)p));

    case MCI_INFO:
        return said(id, msg, flags,
                    do_info(d, flags, (struct mci_info16 *)p));
    }

    if (d->devtype == MCI_DEVTYPE_DIGITAL_VIDEO)
        return said(id, msg, flags, do_video(d, msg, flags, p));

    /*
     * Everything else MCI defines - record, save, cue, the video and
     * overlay families - named once rather than answered, on the terms
     * `sysname.c` set: a program that wanted something is told what,
     * and this is the log line that says which command to look at if
     * one ever does.
     */
    kprintf("mci: command 0x%04x is not one this device answers\n",
            (unsigned)msg);
    return MCIERR_UNRECOGNIZED_COMMAND;
}

DWORD W16mciSendCommand(WORD id, WORD msg, DWORD flags, DWORD parms)
{
    return command(id, msg, flags, parms ? w16_ptr(parms) : 0);
}

/*
 * **WAIT IS A LOOP THAT KEEPS THE MACHINE GOING**: the caller does not
 * return until the play ends, as MCI's wait meant, and meanwhile the
 * film's frames are drawn and presented and every other task runs.
 * Bounded by the play's own length and five seconds, so a device that
 * never says it finished cannot hold a program for ever.
 */
static void wait_done(struct mci_dev *d)
{
    uint32_t ms = (uint32_t)(((uint64_t)d->len * 1000u) / bytes_per_sec(d));
    uint32_t until = timer_ms() + ms + 5000u;

    if (d->devtype == MCI_DEVTYPE_SEQUENCER) until = timer_ms() + d->len + 5000u;
    while (d->used && d->mode == MCI_MODE_PLAY
           && (int32_t)(timer_ms() - until) < 0) {
        mci_deliver();
        msg_present();
        ctx_idle();
    }
}

/* ------------------------------------------------------------------ */
/* The string interface                                               */
/*                                                                    */
/* **MPLAYER SENDS ONE SENTENCE OF IT**, measured rather than assumed: */
/* `status zyzsmag mode` is the only command template in the binary,   */
/* with a sentinel where the alias goes. So this is a real parser for  */
/* the forms that exist rather than a special case for that one - and  */
/* anything it cannot parse is MCIERR_UNRECOGNIZED_COMMAND, which is a */
/* documented answer a caller checks for.                              */
/* ------------------------------------------------------------------ */

#define MCI_TOKENS 16
#define MCI_TOKLEN 64

static int tokenize(const char *s, char tok[MCI_TOKENS][MCI_TOKLEN])
{
    int n = 0;

    while (*s && n < MCI_TOKENS) {
        int i = 0;
        char quote = 0;

        while (*s == ' ' || *s == '\t') s++;
        if (!*s) break;

        /* A quoted element name, because a path may contain a space and
           the whole point of the string interface is that a person can
           type one. */
        if (*s == '"') { quote = '"'; s++; }

        while (*s && i < MCI_TOKLEN - 1) {
            if (quote) { if (*s == quote) { s++; break; } }
            else if (*s == ' ' || *s == '\t') break;
            tok[n][i++] = *s++;
        }
        tok[n][i] = 0;
        n++;
    }
    return n;
}

static DWORD str_status(struct mci_dev *d, const char *item,
                        DWORD lpret, WORD retlen)
{
    struct mci_status16 s;
    DWORD err;
    char buf[24];

    s.dwCallback = 0;
    s.dwTrack = 0;

    if (ieq(item, "mode"))                 s.dwItem = MCI_STATUS_MODE;
    else if (ieq(item, "position"))        s.dwItem = MCI_STATUS_POSITION;
    else if (ieq(item, "length"))          s.dwItem = MCI_STATUS_LENGTH;
    else if (ieq(item, "ready"))           s.dwItem = MCI_STATUS_READY;
    else if (ieq(item, "time"))            s.dwItem = MCI_STATUS_TIME_FORMAT;
    else if (ieq(item, "channels"))        s.dwItem = MCI_WAVE_STATUS_CHANNELS;
    else if (ieq(item, "samplespersec"))
        s.dwItem = MCI_WAVE_STATUS_SAMPLESPERSEC;
    else if (ieq(item, "bitspersample"))
        s.dwItem = MCI_WAVE_STATUS_BITSPERSAMPLE;
    else return MCIERR_UNRECOGNIZED_KEYWORD;

    err = do_status(d, MCI_STATUS_ITEM, &s);
    if (err) return err;

    /*
     * **A STATUS ANSWERS WITH A WORD, NOT A NUMBER, WHERE ONE EXISTS.**
     * `status x mode` is what MPLAYER sends, and what it expects back
     * is "playing" or "stopped" - a caller comparing that against the
     * digits of MCI_MODE_PLAY would never match.
     */
    if (s.dwItem == MCI_STATUS_MODE) {
        const char *w = "stopped";

        switch ((int)s.dwReturn) {
        case MCI_MODE_PLAY:      w = "playing";   break;
        case MCI_MODE_PAUSE:     w = "paused";    break;
        case MCI_MODE_SEEK:      w = "seeking";   break;
        case MCI_MODE_RECORD:    w = "recording"; break;
        case MCI_MODE_OPEN:      w = "open";      break;
        case MCI_MODE_NOT_READY: w = "not ready"; break;
        }
        return put_string(lpret, retlen, w);
    }
    if (s.dwItem == MCI_STATUS_READY)
        return put_string(lpret, retlen, s.dwReturn ? "true" : "false");
    if (s.dwItem == MCI_STATUS_TIME_FORMAT) {
        const char *w = "milliseconds";

        if (s.dwReturn == MCI_FORMAT_BYTES)   w = "bytes";
        if (s.dwReturn == MCI_FORMAT_SAMPLES) w = "samples";
        if (s.dwReturn == MCI_FORMAT_FRAMES)  w = "frames";
        return put_string(lpret, retlen, w);
    }

    /* Everything else is a number, written out here because there is no
       libc down here to do it. */
    {
        uint32_t v = s.dwReturn;
        int i = 0, j;
        char rev[24];

        if (!v) rev[i++] = '0';
        while (v) { rev[i++] = (char)('0' + (v % 10)); v /= 10; }
        for (j = 0; j < i; j++) buf[j] = rev[i - 1 - j];
        buf[i] = 0;
    }
    return put_string(lpret, retlen, buf);
}

static DWORD str_command(struct mci_dev *d, char tok[][MCI_TOKLEN], int n,
                         DWORD lpret, WORD retlen, WORD hwnd);

DWORD W16mciSendString(DWORD lpcmd, DWORD lpret, WORD retlen, WORD hwnd)
{
    const char *cmd = (const char *)w16_ptr(lpcmd);
    char tok[MCI_TOKENS][MCI_TOKLEN];
    struct mci_dev *d;
    int n;

    if (!cmd || !*cmd) return MCIERR_MISSING_COMMAND_STRING;

    /* An answer buffer is emptied first, because a caller that gets an
       error reads it anyway and a stale one reads as a result. */
    if (lpret && retlen) {
        char *out = (char *)w16_ptr(lpret);

        if (out) out[0] = 0;
    }

    n = tokenize(cmd, tok);
    if (n < 1) return MCIERR_MISSING_COMMAND_STRING;

    kprintf("mci: \"%s\"\n", cmd);

    if (ieq(tok[0], "open")) {
        const char *type = 0, *alias = 0;
        int i;

        if (n < 2) return MCIERR_MISSING_STRING_ARGUMENT;

        /*
         * `open <element> [type <type>] [alias <name>]`, and each
         * keyword takes the token after it - so a keyword at the end
         * with nothing following is a missing parameter rather than a
         * silently ignored word.
         */
        for (i = 2; i < n; i++) {
            if (ieq(tok[i], "alias")) {
                if (i + 1 >= n) return MCIERR_MISSING_PARAMETER;
                alias = tok[++i];
            } else if (ieq(tok[i], "type")) {
                if (i + 1 >= n) return MCIERR_MISSING_PARAMETER;
                type = tok[++i];
            } else if (ieq(tok[i], "parent") && i + 1 < n) {
                uint32_t h;

                if (!parse_uint(tok[++i], &h)) return MCIERR_BAD_INTEGER;
                g_open_parent = h;
            } else if (ieq(tok[i], "style") && i + 1 < n) {
                i++;        /* child, popup, overlapped: one window here */
            } else if (ieq(tok[i], "notify") || ieq(tok[i], "wait")) {
            } else if (ieq(tok[i], "shareable")) {
                /* Accepted and meaningless: nothing here opens a device
                   twice, so sharing one has nothing to arbitrate. */
            } else {
                return MCIERR_UNRECOGNIZED_KEYWORD;
            }
        }
        {
            DWORD err = open_element(tok[1], type, alias, 0);

            g_open_parent = 0;
            return err;
        }
    }

    if (n < 2) return MCIERR_MISSING_STRING_ARGUMENT;

    d = dev_by_name(tok[1]);
    if (!d) return MCIERR_INVALID_DEVICE_NAME;

    if (ieq(tok[0], "status")) {
        if (n < 3) return MCIERR_MISSING_PARAMETER;
        /* The digital video items are two words: "window handle". */
        if (n >= 4 && d->devtype == MCI_DEVTYPE_DIGITAL_VIDEO) {
            struct mci_status16 st;
            DWORD item = 0;

            if (ieq(tok[2], "window") && ieq(tok[3], "handle"))
                item = MCI_DGV_STATUS_HWND;
            else if (ieq(tok[2], "window") && ieq(tok[3], "visible"))
                item = MCI_DGV_STATUS_WINDOW_VISIBLE;
            else if (ieq(tok[2], "frame") && ieq(tok[3], "rate"))
                item = MCI_DGV_STATUS_FRAME_RATE;
            if (item) {
                char buf[16], rev[16];
                uint32_t v;
                int i = 0, j;
                DWORD err;

                st.dwCallback = 0; st.dwTrack = 0; st.dwItem = item;
                err = do_status(d, MCI_STATUS_ITEM, &st);
                if (err) return err;
                v = st.dwReturn;
                if (item == MCI_DGV_STATUS_WINDOW_VISIBLE)
                    return put_string(lpret, retlen, v ? "true" : "false");
                if (!v) rev[i++] = '0';
                while (v) { rev[i++] = (char)('0' + v % 10); v /= 10; }
                for (j = 0; j < i; j++) buf[j] = rev[i - 1 - j];
                buf[i] = 0;
                return put_string(lpret, retlen, buf);
            }
        }
        return str_status(d, tok[2], lpret, retlen);
    }
    return str_command(d, tok, n, lpret, retlen, hwnd);
}

/*
 * The device commands as sentences: each one builds the structure the
 * command interface would have been handed and goes through command(),
 * so there is one implementation of what a command means. The words
 * and the flags are MCIAVI's and MCI's own command tables'.
 */
static int word_is(char tok[][MCI_TOKLEN], int n, int i, const char *w)
{
    return i < n && ieq(tok[i], w);
}

static DWORD str_command(struct mci_dev *d, char tok[][MCI_TOKLEN], int n,
                         DWORD lpret, WORD retlen, WORD hwnd)
{
    WORD id = id_of(d);
    DWORD flags = 0, err;
    int i;

    /* notify and wait may end any of them. */
    for (i = 2; i < n; i++) {
        if (ieq(tok[i], "notify")) flags |= MCI_NOTIFY;
        else if (ieq(tok[i], "wait")) flags |= MCI_WAIT;
    }

    if (ieq(tok[0], "play")) {
        struct mci_play16 p;

        p.dwCallback = hwnd; p.dwFrom = 0; p.dwTo = 0;
        for (i = 2; i < n; i++) {
            if (ieq(tok[i], "from") && i + 1 < n) {
                if (!parse_uint(tok[++i], &p.dwFrom)) return MCIERR_BAD_INTEGER;
                flags |= MCI_FROM;
            } else if (ieq(tok[i], "to") && i + 1 < n) {
                if (!parse_uint(tok[++i], &p.dwTo)) return MCIERR_BAD_INTEGER;
                flags |= MCI_TO;
            }
        }
        return command(id, MCI_PLAY, flags, &p);
    }
    if (ieq(tok[0], "stop") || ieq(tok[0], "pause")
        || ieq(tok[0], "resume") || ieq(tok[0], "close")) {
        struct mci_generic16 g;

        g.dwCallback = hwnd;
        err = command(id, ieq(tok[0], "stop") ? MCI_STOP
                          : ieq(tok[0], "pause") ? MCI_PAUSE
                          : ieq(tok[0], "resume") ? MCI_RESUME : MCI_CLOSE,
                      flags, &g);
        return err;
    }
    if (ieq(tok[0], "seek")) {
        struct mci_seek16 sk;

        sk.dwCallback = hwnd; sk.dwTo = 0;
        if (word_is(tok, n, 2, "to") && word_is(tok, n, 3, "start"))
            flags |= MCI_SEEK_TO_START;
        else if (word_is(tok, n, 2, "to") && word_is(tok, n, 3, "end"))
            flags |= MCI_SEEK_TO_END;
        else if (word_is(tok, n, 2, "to") && n > 3) {
            if (!parse_uint(tok[3], &sk.dwTo)) return MCIERR_BAD_INTEGER;
            flags |= MCI_TO;
        } else return MCIERR_MISSING_PARAMETER;
        return command(id, MCI_SEEK, flags, &sk);
    }
    if (ieq(tok[0], "set")) {
        struct mci_set16 st;

        st.dwCallback = hwnd; st.dwTimeFormat = 0; st.dwAudio = 0;
        for (i = 2; i < n; i++) {
            if (ieq(tok[i], "time") && word_is(tok, n, i + 1, "format")
                && i + 2 < n) {
                const char *f = tok[i + 2];

                if (ieq(f, "milliseconds") || ieq(f, "ms"))
                    st.dwTimeFormat = MCI_FORMAT_MILLISECONDS;
                else if (ieq(f, "frames")) st.dwTimeFormat = MCI_FORMAT_FRAMES;
                else if (ieq(f, "bytes")) st.dwTimeFormat = MCI_FORMAT_BYTES;
                else if (ieq(f, "samples")) st.dwTimeFormat = MCI_FORMAT_SAMPLES;
                else return MCIERR_BAD_TIME_FORMAT;
                flags |= MCI_SET_TIME_FORMAT;
                i += 2;
            } else if (ieq(tok[i], "audio")) {
                flags |= MCI_SET_AUDIO;
            } else if (ieq(tok[i], "on")) {
                flags |= MCI_SET_ON;
            } else if (ieq(tok[i], "off")) {
                flags |= MCI_SET_OFF;
            }
        }
        /* "set video on" and the like are accepted with nothing to do. */
        if (!(flags & (MCI_SET_TIME_FORMAT | MCI_SET_AUDIO))) return 0;
        return command(id, MCI_SET, flags, &st);
    }
    if (ieq(tok[0], "info")) {
        const char *w = 0;

        if (word_is(tok, n, 2, "file")) w = d->file;
        else if (word_is(tok, n, 2, "product"))
            w = d->devtype == MCI_DEVTYPE_SEQUENCER ? "Mullion MIDI Sequencer"
              : d->devtype == MCI_DEVTYPE_DIGITAL_VIDEO ? "Mullion Video"
              : "Mullion Waveform Audio";
        if (!w) return MCIERR_MISSING_PARAMETER;
        return put_string(lpret, retlen, w);
    }

    /* The digital video sentences. */
    if (d->devtype == MCI_DEVTYPE_DIGITAL_VIDEO) {
        if (ieq(tok[0], "window")) {
            for (i = 2; i < n; i++) {
                if (ieq(tok[i], "handle") && i + 1 < n) {
                    uint32_t h = 0;

                    if (!ieq(tok[i + 1], "default")
                        && !parse_uint(tok[i + 1], &h))
                        return MCIERR_BAD_INTEGER;
                    mciavi_set_window(d->vid, (HWND)h);
                    i++;
                } else if (ieq(tok[i], "state") && i + 1 < n) {
                    static const struct { const char *w; int c; } st[] = {
                        { "hide", 0 }, { "show", 5 }, { "minimize", 6 },
                        { "restore", 9 }, { "maximized", 3 },
                        { "minimized", 2 }, { "na", 8 }, { "noactivate", 4 },
                        { "normal", 1 },
                    };
                    int k, c = -1;

                    /* "state show", and "state show normal" by its last
                       word. */
                    for (i++; i < n; i++)
                        for (k = 0; k < (int)(sizeof st / sizeof st[0]); k++)
                            if (ieq(tok[i], st[k].w)) c = st[k].c;
                    if (c < 0) return MCIERR_MISSING_PARAMETER;
                    mciavi_window_state(d->vid, c);
                } else if (ieq(tok[i], "text") && i + 1 < n) {
                    mciavi_window_text(d->vid, tok[++i]);
                }
            }
            return 0;
        }
        if (ieq(tok[0], "put") || ieq(tok[0], "where")) {
            int which = MCIAVI_DESTINATION;
            RECT rc;

            if (word_is(tok, n, 2, "source")) which = MCIAVI_SOURCE;
            else if (word_is(tok, n, 2, "window")) which = MCIAVI_WINDOW;
            if (!d->vid) return MCIERR_DEVICE_NOT_READY;
            if (ieq(tok[0], "where")) {
                char buf[48];
                int16_t q[4];
                int k, o = 0;

                mciavi_where(d->vid, which, &rc);
                q[0] = (int16_t)rc.left; q[1] = (int16_t)rc.top;
                q[2] = (int16_t)rc.right; q[3] = (int16_t)rc.bottom;
                for (k = 0; k < 4; k++) {
                    int v = q[k], j = 0;
                    char rev[8];

                    if (k) buf[o++] = ' ';
                    if (v < 0) { buf[o++] = '-'; v = -v; }
                    do { rev[j++] = (char)('0' + v % 10); v /= 10; } while (v);
                    while (j) buf[o++] = rev[--j];
                }
                buf[o] = 0;
                return put_string(lpret, retlen, buf);
            }
            for (i = 3; i < n; i++)
                if (ieq(tok[i], "at") && i + 4 < n) {
                    uint32_t v[4];
                    int k;

                    for (k = 0; k < 4; k++) {
                        const char *t = tok[i + 1 + k];
                        int neg = *t == '-';

                        if (!parse_uint(t + neg, &v[k])) return MCIERR_BAD_INTEGER;
                        if (neg) v[k] = (uint32_t)-(int32_t)v[k];
                    }
                    rc.left = (int16_t)v[0]; rc.top = (int16_t)v[1];
                    rc.right = (int16_t)v[2]; rc.bottom = (int16_t)v[3];
                    mciavi_put(d->vid, which, &rc);
                    return 0;
                }
            return MCIERR_MISSING_PARAMETER;
        }
        if (ieq(tok[0], "update")) {
            struct mci_dgv_update16 u;

            u.dwCallback = hwnd; u.hDC = 0; u.wReserved0 = 0;
            u.rc.left = u.rc.top = u.rc.right = u.rc.bottom = 0;
            for (i = 2; i < n; i++)
                if (ieq(tok[i], "hdc") && i + 1 < n) {
                    uint32_t h;

                    if (!parse_uint(tok[++i], &h)) return MCIERR_BAD_INTEGER;
                    u.hDC = (WORD)h;
                    flags |= MCI_DGV_UPDATE_HDC;
                }
            return command(id, MCI_UPDATE, flags, &u);
        }
        if (ieq(tok[0], "step")) {
            struct mci_dgv_step16 sp;

            sp.dwCallback = hwnd; sp.dwFrames = 1;
            for (i = 2; i < n; i++) {
                if (ieq(tok[i], "reverse")) flags |= MCI_DGV_STEP_REVERSE;
                else if (ieq(tok[i], "by") && i + 1 < n) {
                    if (!parse_uint(tok[++i], &sp.dwFrames))
                        return MCIERR_BAD_INTEGER;
                    flags |= MCI_DGV_STEP_FRAMES;
                }
            }
            return command(id, MCI_STEP, flags, &sp);
        }
        if (ieq(tok[0], "realize") || ieq(tok[0], "setaudio")
            || ieq(tok[0], "setvideo") || ieq(tok[0], "signal")
            || ieq(tok[0], "cue"))
            return 0;
    }
    (void)lpret;

    kprintf("mci: \"%s\" is not a command this device answers\n", tok[0]);
    return MCIERR_UNRECOGNIZED_COMMAND;
}

/* ------------------------------------------------------------------ */
/* The errors a program shows the user, in this project's words     */
/* ------------------------------------------------------------------ */

WORD W16mciGetErrorString(DWORD err, DWORD lpbuf, WORD len)
{
    const char *s = 0;

    switch (err) {
    case 0: s = "No error."; break;
    case MCIERR_INVALID_DEVICE_ID:
        s = "No open device has that name or number.";
        break;
    case MCIERR_UNRECOGNIZED_KEYWORD:
        s = "The device does not know one of the words in that command.";
        break;
    case MCIERR_UNRECOGNIZED_COMMAND:
        s = "The device does not know that command."; break;
    case MCIERR_INVALID_DEVICE_NAME:
        s = "No open device has that name or number.";
        break;
    case MCIERR_OUT_OF_MEMORY:
        s = "There is not enough memory for that."; break;
    case MCIERR_DEVICE_OPEN:
        s = "This program already uses that name for another "
            "device."; break;
    case MCIERR_MISSING_COMMAND_STRING:
        s = "The command string is empty."; break;
    case MCIERR_MISSING_STRING_ARGUMENT:
        s = "That command needs a word or a name after it.";
        break;
    case MCIERR_BAD_INTEGER:
        s = "That should be a whole number."; break;
    case MCIERR_MISSING_PARAMETER:
        s = "That command needs a value after it."; break;
    case MCIERR_UNSUPPORTED_FUNCTION:
        s = "This device cannot carry out that "
            "command."; break;
    case MCIERR_FILE_NOT_FOUND:
        s = "There is no such file."; break;
    case MCIERR_DEVICE_NOT_READY:
        s = "The device is not ready yet."; break;
    case MCIERR_INTERNAL:
        s = "MCI could not be started."; break;
    case MCIERR_OUTOFRANGE:
        s = "A value is too large or too small for that "
            "command."; break;
    case MCIERR_DEVICE_TYPE_REQUIRED:
        s = "This computer has no such device."; break;
    case MCIERR_DUPLICATE_ALIAS:
        s = "This program already uses that alias.";
        break;
    case MCIERR_BAD_TIME_FORMAT:
        s = "That is not a time format the device knows."; break;
    case MCIERR_INVALID_FILE:
        s = "That device cannot play this "
            "file."; break;
    case MCIERR_NULL_PARAMETER_BLOCK:
        s = "The command came with no parameters at all."; break;
    case MCIERR_FILENAME_REQUIRED:
        s = "That is not a usable filename."; break;
    case MCIERR_DEVICE_NOT_INSTALLED:
        s = "This computer has no such device."; break;
    case MCIERR_FILE_READ:
        s = "The file could not be read."; break;
    }

    /*
     * **AN ERROR NOBODY DEFINED IS A REFUSAL RATHER THAN A SENTENCE.**
     * mciGetErrorString returns FALSE for a code it does not know, and
     * inventing wording would put a message this project made up in
     * front of somebody as though Microsoft had written it.
     */
    if (!s) return 0;
    return put_string(lpbuf, len, s) == 0 ? 1 : 0;
}

/* ------------------------------------------------------------------ */
/* sndPlaySound                                                       */
/*                                                                    */
/* Four binaries want it - MSHEARTS, SND.CPL, WINCHAT and WINPOPUP -   */
/* and MPLAYER is not one of them, so it gets no application running.  */
/* It is here because it is a few lines on top of a reader that has to */
/* exist anyway, and because it is how a program plays a system sound. */
/*                                                                    */
/* **THE NAME IS AN ENTRY IN WIN.INI BEFORE IT IS A FILENAME**, which  */
/* is the whole of what distinguishes it from playing a file: a        */
/* program asks for "SystemStart" and the `[sounds]` section says      */
/* which file that is on THIS machine.                                 */
/* ------------------------------------------------------------------ */

static WORD g_snd_dev;

WORD W16sndPlaySound(DWORD lpname, WORD flags)
{
    const char *name = lpname ? (const char *)w16_ptr(lpname) : 0;
    struct mci_dev *d = 0;
    char path[MCI_PATH_MAX];
    char entry[MCI_PATH_MAX];
    int i;

    /* A null name stops whatever is playing, which is the documented
       way to silence a looping sound. */
    if (g_snd_dev) {
        struct mci_dev *o = dev_of(g_snd_dev);

        if (o) release(o);
        g_snd_dev = 0;
    }
    if (!name || !*name) return 1;

    if (flags & SND_MEMORY) {
        kprintf("snd: sndPlaySound from memory is not implemented\n");
        return 0;
    }

    /*
     * `[sounds]` holds `entry=file, description`, so what comes back
     * has to be cut at the comma - and a name that is not an entry is
     * taken as a filename, which is what the interface promises.
     */
    copy_str(path, name, MCI_PATH_MAX);
    if (profile_get(w16_win_ini(), "sounds", name, "",
                    entry, sizeof(entry)) > 0) {
        for (i = 0; entry[i]; i++)
            if (entry[i] == ',') { entry[i] = 0; break; }
        while (i > 0 && entry[i - 1] == ' ') entry[--i] = 0;
        if (entry[0]) copy_str(path, entry, MCI_PATH_MAX);
    }

    for (i = 0; i < MCI_DEVS; i++)
        if (!g_dev[i].used) { d = &g_dev[i]; break; }
    if (!d) return 0;

    d->used = 1;
    d->owner = task_cur();
    d->wave = 0;
    d->written = d->base = d->pos = 0;
    d->notify = 0;
    d->devtype = MCI_DEVTYPE_WAVEFORM_AUDIO;
    d->time_format = MCI_FORMAT_MILLISECONDS;
    d->mode = MCI_MODE_STOP;
    d->data = 0;
    copy_str(d->file, path, MCI_PATH_MAX);
    copy_str(d->alias, path, MCI_ALIAS_MAX);

    if (load_file(d, path)) {
        d->used = 0;
        /*
         * **SND_NODEFAULT IS WHAT A CALLER SAYS WHEN SILENCE IS BETTER
         * THAN THE WRONG NOISE.** Without it, a name that names nothing
         * plays the system default - and there is no default sound in
         * this distribution, because every one would be artwork nobody
         * has drawn. So both paths are silent here and only the return
         * value tells them apart.
         */
        return 0;
    }

    if (do_play(d, 0, 0)) { release(d); return 0; }

    /*
     * **SND_SYNC IS ZERO, SO THE DEFAULT IS TO WAIT** - and this does
     * not, which is a deviation worth stating rather than hiding. A
     * synchronous play would have to pump messages or block the only
     * task there is, and a Win16 task is never preempted here: blocking
     * inside sndPlaySound would stop the machine for the length of the
     * sound. Every caller in the distribution passes SND_ASYNC.
     */
    if (!(flags & SND_ASYNC))
        kprintf("snd: sndPlaySound(\"%s\") asked to wait; it does not\n",
                name);

    g_snd_dev = id_of(d);
    return 1;
}

/* ------------------------------------------------------------------ */
/* Finishing                                                          */
/* ------------------------------------------------------------------ */

/*
 * Called from the message loop beside `wave_deliver`, and for the same
 * reason: what happens here is a PostMessage and a device close, and
 * neither belongs in the timer interrupt that decided the queue was
 * empty.
 *
 * **IT ASKS THE WAVE DEVICE RATHER THAN BEING TOLD**, which is the one
 * design decision in this function. A native write has no WAVEHDR, so
 * there is nothing for `wave_deliver` to mark and nobody for it to
 * post to - and a callback from there into here would be a second way
 * for a buffer to be finished with. Comparing what was written against
 * what has been played is one.
 */
void mci_deliver(void)
{
    int i;

    for (i = 0; i < MCI_DEVS; i++) {
        struct mci_dev *d = &g_dev[i];

        /* A film shows the frame its sound has reached. */
        if (d->used && d->vid) mciavi_show(d->vid, cur_frame(d));

        /* A sequence that reached its end: the timer has said so and the
           notes are let go here, where a message may be posted. */
        if (d->used && d->devtype == MCI_DEVTYPE_SEQUENCER
            && d->mode == MCI_MODE_PLAY && seq_finished(&d->seq)) {
            d->pos = d->to;
            seq_stop(&d->seq);
            d->mode = MCI_MODE_STOP;
            if (d->notify) {
                PostMessage((HWND)(WORD)d->notify, MM_MCINOTIFY,
                            (WPARAM)MCI_NOTIFY_SUCCESSFUL, (LPARAM)id_of(d));
                d->notify = 0;
            }
            continue;
        }

        if (!d->used || !d->wave) continue;
        if (d->mode != MCI_MODE_PLAY) continue;
        if (wave_busy(d->wave)) continue;

        /*
         * The queue is empty, which means the device has finished
         * READING rather than that the last sample has been heard - the
         * card still holds up to a period. That difference is about
         * twenty milliseconds and is invisible to a transport bar; it
         * is written down because a program timing itself against
         * MM_MCINOTIFY would see it.
         */
        d->pos = d->base + d->written;
        if (d->pos > d->len) d->pos = d->len;
        d->mode = MCI_MODE_STOP;

        W16WaveOutClose(d->wave);
        d->wave = 0;
        d->written = 0;

        if (d->notify) {
            PostMessage((HWND)(WORD)d->notify, MM_MCINOTIFY,
                        (WPARAM)MCI_NOTIFY_SUCCESSFUL, (LPARAM)id_of(d));
            d->notify = 0;
        }

        /* A sound started by sndPlaySound owns its device and gives it
           back, because nobody else holds a handle to close it. */
        if (g_snd_dev == id_of(d)) { release(d); g_snd_dev = 0; }
    }
}

void mci_task_ended(int task)
{
    int i, n = 0;

    for (i = 0; i < MCI_DEVS; i++) {
        struct mci_dev *d = &g_dev[i];

        if (!d->used || !task || d->owner != task) continue;
        release(d);
        n++;
    }
    if (g_snd_dev && !dev_of(g_snd_dev)) g_snd_dev = 0;
    if (n) kprintf("mci: %d device(s) closed with the task\n", n);
}

/* A key written where it is missing, and never over one that is there. */
static void add_if_missing(const char *ini, const char *sec, const char *key,
                           const char *val)
{
    char got[40];

    if (profile_get(ini, sec, key, "", got, sizeof got) > 0) return;
    if (!vfs_writable(ini)) return;
    if (profile_write(ini, sec, key, val))
        kprintf("mci: %s=%s added to [%s] in %s\n", key, val, sec, ini);
}

void mci_init(void)
{
    char got[32];
    int have;

    mciavi_init();

    /*
     * Say what the disk says, once, because it is the answer to the
     * question every later failure will raise: MPLAYER cannot play a
     * file whose extension nothing claims, and the place that claim
     * lives is a file rather than this kernel.
     */
    have = profile_get(w16_win_ini(), "MCI Extensions", "wav", "",
                       got, sizeof(got)) > 0;
    kprintf("mci: waveaudio, and [MCI Extensions] %s\n",
            have ? "maps wav to it" : "does not name it");

    /*
     * **AN INSTALLED SYSTEM KEEPS THE INI FILES IT WAS FIRST GIVEN**, and
     * an update writes only the slots - so a machine made before
     * milestone 29 has no sequencer in them, and a .MID opened by its
     * extension finds nothing. The keys are added where they are
     * missing, one at a time, so that a file somebody edited keeps
     * everything else; only to files that already name waveaudio, which
     * is what says they are this system's own; and behind the volume
     * gate, like every other write.
     */
    if (have) {
        static char mplayer[64];
        const char *dir = w16_windows_dir(), *t = "\\MPLAYER.INI";
        int n = 0;

        add_if_missing(w16_win_ini(), "MCI Extensions", "mid", "sequencer");
        add_if_missing(w16_win_ini(), "MCI Extensions", "avi", "AVIVideo");
        add_if_missing(w16_win_ini(), "MCI Extensions", "rmi", "sequencer");
        /* And a boot log opened from File Manager goes to Notepad, as a
           .TXT does: an addition of this project's, December 2026,
           because the logs are what a user is asked to send. */
        add_if_missing(w16_win_ini(), "Extensions", "log", "notepad.exe ^.log");
        if (profile_get(w16_system_ini(), "mci", "waveaudio", "", got,
                        sizeof got) > 0)
        {
            add_if_missing(w16_system_ini(), "mci", "sequencer",
                           "mciseq.drv");
            add_if_missing(w16_system_ini(), "mci", "AVIVideo",
                           "mciavi.drv");
        }
        while (*dir && n < 50) mplayer[n++] = *dir++;
        while (*t) mplayer[n++] = *t++;
        mplayer[n] = 0;
        if (profile_get(mplayer, "Devices", "waveaudio", "", got,
                        sizeof got) > 0)
            add_if_missing(mplayer, "Devices", "sequencer",
                           "16,MIDI Sequencer");
    }
}

/* ------------------------------------------------------------------ */
/* The check                                                          */
/*                                                                    */
/* **THE FILE IS WRITTEN BEFORE IT IS PLAYED**, which is what makes    */
/* this checkable at all: MCI opens an ELEMENT, so a check with no     */
/* element checks nothing - and the four WAVs the distribution ships   */
/* are Microsoft's. So `tools/mkwav.py` generates one on the terms the */
/* font and the icons are generated on, held as the arithmetic that    */
/* produces it so that anyone can see where every sample came from,    */
/* and `mkdisk.sh` puts it on the volumes this project builds.         */
/* ------------------------------------------------------------------ */

static char g_check_wav[32];

/* Beside WIN.INI, in the Windows directory vfs.c chose. */
static void check_wav_path(void)
{
    const char *d = w16_windows_dir(), *t = "\\CHECK.WAV";
    int n = 0;

    while (*d) g_check_wav[n++] = *d++;
    while (*t) g_check_wav[n++] = *t++;
    g_check_wav[n] = 0;
}

void mci_selftest(void)
{
    struct mci_dev *d;
    WORD id = 0;
    struct mci_status16 st;
    struct mci_getdevcaps16 cp;
    struct mci_set16 sp;
    int score = 0, spins;
    DWORD err;

    if (!snd_available()) {
        kprintf("mci: no sound card, device check skipped\n");
        return;
    }
    check_wav_path();

    /*
     * 1. **AN EXTENSION NOTHING CLAIMS IS A DIFFERENT REFUSAL FROM A
     *    FILE THAT IS NOT THERE**, and both differ again from a device
     *    type nobody has. Four ways an open can fail and four numbers,
     *    because what a program shows the user is whichever sentence
     *    mciGetErrorString turns them into.
     */
    if (open_element("C:\\NOSUCH.WAV", 0, 0, &id) == MCIERR_FILE_NOT_FOUND
        && open_element(w16_win_ini(), 0, 0, &id)
           == MCIERR_DEVICE_TYPE_REQUIRED
        && open_element(g_check_wav, "cdaudio", 0, &id)
           == MCIERR_DEVICE_NOT_INSTALLED
        && open_element("", 0, 0, &id) == MCIERR_FILENAME_REQUIRED)
        score += 1;

    /*
     * 2. And the file opens, with the extension looked up in WIN.INI
     *    rather than named - which is the path MPLAYER takes.
     */
    err = open_element(g_check_wav, 0, "check", &id);
    if (err) {
        kprintf("mci: selftest cannot open %s (%u), skipped\n",
                g_check_wav, (unsigned)err);
        return;
    }
    d = dev_of(id);
    if (!d) { kprintf("mci: selftest lost its device\n"); return; }
    score += 2;

    /*
     * 3. **WHAT THE READER FOUND IS WHAT mkwav.py PUT THERE**, which is
     *    the end-to-end half of riff.c's own check: 11025 Hz eight-bit
     *    mono and exactly one second, so the length is 1000 in
     *    milliseconds and 11025 in bytes.
     */
    if (d->fmt.rate == 11025 && d->fmt.channels == 1 && d->fmt.bits == 8
        && d->fmt.align == 1 && d->len == 11025)
        score += 4;

    /* 4. A duplicate alias is refused, which is what stops a second
          open silently shadowing the first in the string interface. */
    if (open_element(g_check_wav, 0, "check", 0) == MCIERR_DUPLICATE_ALIAS)
        score += 8;

    /*
     * 5. **THE TIME FORMAT IS AN ANSWER AND A QUESTION.** Milliseconds
     *    is the default and MPLAYER refuses a device that has not got
     *    it; bytes and samples are the other two this device can count
     *    in; and one it cannot is refused rather than accepted and
     *    ignored, because a program told yes would seek somewhere else
     *    entirely.
     */
    st.dwCallback = 0;
    st.dwTrack = 0;
    st.dwItem = MCI_STATUS_LENGTH;
    sp.dwCallback = 0;
    sp.dwAudio = 0;

    if (do_status(d, MCI_STATUS_ITEM, &st) == 0 && st.dwReturn == 1000) {
        sp.dwTimeFormat = MCI_FORMAT_BYTES;
        if (do_set(d, MCI_SET_TIME_FORMAT, &sp) == 0
            && do_status(d, MCI_STATUS_ITEM, &st) == 0
            && st.dwReturn == 11025) {
            sp.dwTimeFormat = MCI_FORMAT_SAMPLES;
            if (do_set(d, MCI_SET_TIME_FORMAT, &sp) == 0
                && do_status(d, MCI_STATUS_ITEM, &st) == 0
                && st.dwReturn == 11025) {
                sp.dwTimeFormat = 3;        /* MCI_FORMAT_FRAMES */
                if (do_set(d, MCI_SET_TIME_FORMAT, &sp)
                    == MCIERR_BAD_TIME_FORMAT)
                    score += 16;
            }
        }
    }
    sp.dwTimeFormat = MCI_FORMAT_MILLISECONDS;
    do_set(d, MCI_SET_TIME_FORMAT, &sp);

    /*
     * 6. The capabilities, and the one that matters is CAN_RECORD:
     *    `ac97.c` has no capture path, so a device that said yes would
     *    put a Record button on a machine that cannot use one. That is
     *    16.28's refusal one layer up, where a program can see it.
     */
    cp.dwCallback = 0;
    cp.dwItem = MCI_GETDEVCAPS_CAN_PLAY;
    if (do_getdevcaps(d, MCI_GETDEVCAPS_ITEM, &cp) == 0 && cp.dwReturn) {
        cp.dwItem = MCI_GETDEVCAPS_CAN_RECORD;
        if (do_getdevcaps(d, MCI_GETDEVCAPS_ITEM, &cp) == 0
            && cp.dwReturn == 0) {
            cp.dwItem = MCI_GETDEVCAPS_DEVICE_TYPE;
            if (do_getdevcaps(d, MCI_GETDEVCAPS_ITEM, &cp) == 0
                && cp.dwReturn == MCI_DEVTYPE_WAVEFORM_AUDIO)
                score += 32;
        }
    }

    /*
     * 7. **A SEEK WITH NO PARAMETER BLOCK IS A REFUSAL RATHER THAN A
     *    SEEK TO ZERO**, which is the difference between a program
     *    being told it forgot something and a program losing its place.
     *
     *    And then the round trip, which is where the arithmetic is.
     *    **A POSITION IS TRUNCATED RATHER THAN ROUNDED**, because that
     *    is what makes position zero mean byte zero - so a time that
     *    does not land on a byte boundary comes back a millisecond
     *    short, and the check asserts BOTH cases rather than picking
     *    the one that hides it. At 11025 bytes a second a millisecond
     *    is 11.025 bytes, so a multiple of 40 ms is exact and 500 is
     *    5512.5 bytes, which truncates to 5512 and reads back as 499.
     */
    st.dwItem = MCI_STATUS_POSITION;
    if (W16mciSendCommand(id, MCI_SEEK, MCI_TO, 0)
        == MCIERR_NULL_PARAMETER_BLOCK) {
        stop_playing(d);

        d->pos = to_bytes(d, 480);
        if (d->pos == 5292
            && do_status(d, MCI_STATUS_ITEM, &st) == 0
            && st.dwReturn == 480) {
            d->pos = to_bytes(d, 500);
            if (d->pos == 5512
                && do_status(d, MCI_STATUS_ITEM, &st) == 0
                && st.dwReturn == 499)
                score += 64;
        }
    }

    /*
     * 8. **AND IT PLAYS.** From 200 ms to 400 ms of a one-second file,
     *    which is 2205 bytes, with MCI_MODE_PLAY while it does - then
     *    the queue runs out, `mci_deliver` notices from the message
     *    loop, and the mode comes back to MCI_MODE_STOP at the position
     *    the play ended at.
     *
     *    Nothing else drives any of that: the samples are fed by the
     *    timer interrupt and the finish is noticed outside it, so a
     *    play that completes is the whole of 16.28 working underneath a
     *    command from 16.29.
     */
    {
        struct mci_play16 pp;

        pp.dwCallback = 0;
        pp.dwFrom = 200;
        pp.dwTo   = 400;

        if (do_play(d, MCI_FROM | MCI_TO, &pp) == 0
            && d->mode == MCI_MODE_PLAY && d->wave) {
            score += 128;

            for (spins = 0; spins < 400; spins++) {
                thread_sleep(1);
                mci_deliver();
                if (d->mode != MCI_MODE_PLAY) break;
            }

            if (d->mode == MCI_MODE_STOP && d->wave == 0) {
                st.dwItem = MCI_STATUS_POSITION;
                if (do_status(d, MCI_STATUS_ITEM, &st) == 0
                    && st.dwReturn >= 395 && st.dwReturn <= 405)
                    score += 256;
            }
        }
    }

    /*
     * 9. **THE STRING INTERFACE, AND THE ONE SENTENCE MPLAYER SENDS.**
     *    `status <alias> mode` has to come back as a WORD rather than
     *    as the digits of MCI_MODE_STOP: a caller comparing "stopped"
     *    against "525" never matches. This is also the only place the
     *    two interfaces are checked to agree about one device.
     */
    {
        WORD sel = W16GlobalAlloc(0x0040 /* GMEM_ZEROINIT */, 256);

        if (sel) {
            DWORD seg = (DWORD)sel << 16;
            char *buf = (char *)w16_ptr(seg);
            char *cmd = buf ? buf + 128 : 0;

            if (buf) {
                copy_str(cmd, "status check mode", 64);
                if (W16mciSendString(seg + 128, seg, 64, 0) == 0
                    && buf[0] == 's' && buf[1] == 't' && buf[6] == 'd') {
                    copy_str(cmd, "status check length", 64);
                    if (W16mciSendString(seg + 128, seg, 64, 0) == 0
                        && buf[0] == '1' && buf[1] == '0' && buf[4] == 0) {
                        copy_str(cmd, "wibble check mode", 64);
                        if (W16mciSendString(seg + 128, seg, 64, 0)
                            == MCIERR_UNRECOGNIZED_COMMAND && buf[0] == 0)
                            score += 512;
                    }
                }

                /* An alias nobody opened is a device NAME error, which
                   is what a program checks to decide whether it has to
                   open one first. */
                copy_str(cmd, "status nosuch mode", 64);
                if (W16mciSendString(seg + 128, seg, 64, 0)
                    == MCIERR_INVALID_DEVICE_NAME)
                    score += 1024;

                /*
                 * 10. mciGetErrorString turns a code into the sentence
                 *     a program puts in front of somebody, and refuses
                 *     one nobody defined rather than inventing wording.
                 */
                buf[0] = 0;
                if (W16mciGetErrorString(MCIERR_FILE_NOT_FOUND, seg, 128)
                    && buf[0] == 'T'
                    && !W16mciGetErrorString(4321, seg, 128))
                    score += 2048;
            }
            W16GlobalFree(sel);
        }
    }

    /* 11. Closing gives the device back, and afterwards the id names
           nothing - the countdown rule checked rather than asserted. */
    release(d);
    if (!dev_of(id)
        && W16mciSendCommand(id, MCI_STATUS, MCI_STATUS_ITEM, 0)
           == MCIERR_INVALID_DEVICE_ID)
        score += 4096;

    kprintf("mci: selftest %s, %d of 8191\n",
            score == 8191 ? "OK" : "FAILED", score);
}

/*
 * The sequencer, end to end (milestone 29): CHECK.MID off the disk -
 * tools/mkmid.py's two seconds, a scale and a drum - opened by its
 * extension, measured, and played for its first 500 ms through the
 * timer into the synthesiser. Five notes start in that time, three of
 * the scale and two drums, and the play ends where it was told to.
 */
void mci_seq_selftest(void)
{
    static char path[40];
    const char *dir = w16_windows_dir(), *t = "\\CHECK.MID";
    struct mci_dev *d;
    struct mci_status16 st;
    struct mci_set16 sp;
    struct mci_play16 pp;
    WORD id = 0;
    uint32_t ok = 0, full = 0, notes;
    int n = 0, spins;
    DWORD err;

#define BIT(c) do { full = (full << 1) | 1; ok = (ok << 1) | ((c) ? 1 : 0); } while (0)

    if (!snd_available()) {
        kprintf("mci: no sound card, sequencer check skipped\n");
        return;
    }
    while (*dir && n < 28) path[n++] = *dir++;
    while (*t) path[n++] = *t++;
    path[n] = 0;

    /* 1. opened by its extension, as a sequencer */
    err = open_element(path, 0, "tune", &id);
    if (err) {
        kprintf("mci: sequencer check cannot open %s (%u), skipped\n",
                path, (unsigned)err);
        return;
    }
    d = dev_of(id);
    if (!d) return;
    BIT(d->devtype == MCI_DEVTYPE_SEQUENCER && d->seq.tracks == 3);

    /* 2. two seconds long, in milliseconds */
    st.dwCallback = 0; st.dwTrack = 0; st.dwItem = MCI_STATUS_LENGTH;
    BIT(do_status(d, MCI_STATUS_ITEM, &st) == 0 && st.dwReturn == 2000);

    /* 3. milliseconds is the only time format a sequencer counts in */
    sp.dwCallback = 0; sp.dwAudio = 0; sp.dwTimeFormat = MCI_FORMAT_BYTES;
    BIT(do_set(d, MCI_SET_TIME_FORMAT, &sp) == MCIERR_BAD_TIME_FORMAT);

    /* 4. a play of the first half second is playing */
    pp.dwCallback = 0; pp.dwFrom = 0; pp.dwTo = 500;
    err = do_play(d, MCI_FROM | MCI_TO, &pp);
    BIT(err == 0 && d->mode == MCI_MODE_PLAY);

    /* 5. and it ends, noticed by mci_deliver, at 500 */
    for (spins = 0; spins < 400 && d->mode == MCI_MODE_PLAY; spins++) {
        thread_sleep(5);
        mci_deliver();
    }
    st.dwItem = MCI_STATUS_POSITION;
    BIT(d->mode == MCI_MODE_STOP && do_status(d, MCI_STATUS_ITEM, &st) == 0
        && st.dwReturn == 500);

    /* 6. five notes reached the synthesiser in that time */
    notes = midi_notes();
    BIT(notes == 5);

    /* 7. a play from the middle, 1750 to the end, ends at the end */
    pp.dwFrom = 1750; pp.dwTo = 2000;
    err = do_play(d, MCI_FROM | MCI_TO, &pp);
    for (spins = 0; spins < 400 && d->mode == MCI_MODE_PLAY; spins++) {
        thread_sleep(5);
        mci_deliver();
    }
    BIT(err == 0 && d->mode == MCI_MODE_STOP && d->pos == 2000);

    /* 8. the port is the MIDI mapper, asked by the number a wave
          device's rate shares - SimCity 2000 plays nothing otherwise */
    st.dwItem = MCI_SEQ_STATUS_PORT;
    BIT(do_status(d, MCI_STATUS_ITEM, &st) == 0
        && st.dwReturn == MCI_SEQ_MAPPER);

    /* 9. 96 ticks a quarter at 500000 us is metrical, 120 a minute */
    st.dwItem = MCI_SEQ_STATUS_DIVTYPE;
    err = do_status(d, MCI_STATUS_ITEM, &st);
    BIT(err == 0 && st.dwReturn == MCI_SEQ_DIV_PPQN);
    st.dwItem = MCI_SEQ_STATUS_TEMPO;
    BIT(do_status(d, MCI_STATUS_ITEM, &st) == 0 && st.dwReturn == 120);

    release(d);
#undef BIT
    kprintf("mci: sequencer selftest %s, %u of %u (%u notes)\n",
            ok == full ? "OK" : "WRONG", ok, full, notes);
}
