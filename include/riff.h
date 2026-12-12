#ifndef WIN311_RIFF_H
#define WIN311_RIFF_H

#include "types.h"

/*
 * riff.h - the reader for the files MCI plays, milestone 16.29.
 *
 * **THIS IS NOT MMIO.** The measurement that sized 16.29 asked which
 * binaries import each MMIO entry point and found two drivers this
 * project replaces rather than loads, plus SOUNDREC.EXE - which needs
 * six OLESVR entry points as well and so cannot run either way. MPLAYER
 * imports none of them. So the READER is needed and the INTERFACE is
 * not, which are different things: this is how the `waveaudio` device
 * gets samples out of a file, and MMIO is how a 1993 program would have
 * got them out itself.
 *
 * It knows nothing about the VFS, about handles or about MCI, and that
 * is deliberate on exactly the terms `region.c` was kept free of GDI:
 * a format reader with no dependencies is one that can be handed a
 * fabricated image and checked against arithmetic, which is what
 * `riff_selftest` does.
 */

#define RIFF_OK            0
#define RIFF_ERR_NOT_RIFF  1    /* does not begin "RIFF"               */
#define RIFF_ERR_NOT_WAVE  2    /* a RIFF file of some other form      */
#define RIFF_ERR_NO_FMT    3    /* no `fmt ` chunk                     */
#define RIFF_ERR_NO_DATA   4    /* no `data` chunk                     */
#define RIFF_ERR_FORMAT    5    /* not PCM, or a width nothing plays   */
#define RIFF_ERR_TRUNCATED 6    /* a chunk runs off the end            */

#define RIFF_PCM           1
#define RIFF_MS_ADPCM      2    /* decoded to PCM by riff_adpcm_decode */
#define RIFF_ADPCM_COEFS  32

struct riff_wave {
    uint16_t format;            /* RIFF_PCM, or RIFF_MS_ADPCM          */
    uint16_t channels;
    uint32_t rate;
    uint32_t avg_bytes;         /* what the file SAYS, not what it is  */
    uint16_t align;
    uint16_t bits;

    uint32_t data_off;          /* where the samples start in the file */
    uint32_t data_len;          /* and how many bytes of them          */

    /* Microsoft ADPCM: samples a block decodes to, and the predictor
       coefficient pairs the fmt chunk carries. */
    uint16_t spb;
    uint16_t ncoef;
    int16_t  coef[RIFF_ADPCM_COEFS][2];
};

/*
 * Parse a whole file image. Returns RIFF_OK or one of the codes above,
 * and fills `w` only on success.
 *
 * **EVERY OFFSET IS CHECKED AGAINST `len` BEFORE IT IS USED**, because
 * this is the one thing in milestone 16.29 that reads a file somebody
 * else chose - the same standard 12.14 set for the image decoders, and
 * for the same reason: a decoder that follows a corrupted file wherever
 * it leads is the failure that matters.
 */
int riff_wave_parse(const uint8_t *buf, uint32_t len, struct riff_wave *w);

const char *riff_error(int err);

/*
 * **MICROSOFT ADPCM, DECODED**, December 2026: how many 16-bit samples,
 * all channels counted, the data chunk decodes to - and the decode
 * itself into `out`, which holds at least that many. Answers the samples
 * written. Nothing is allocated here, so the host can build it.
 */
uint32_t riff_adpcm_samples(const struct riff_wave *w);
uint32_t riff_adpcm_decode(const uint8_t *file, const struct riff_wave *w,
                           int16_t *out, uint32_t max);

/* The 44 bytes in front of `data_bytes` of 16-bit PCM: what a capture of
   a card's output is written as, so that two cards keep one copy. */
void riff_wave_header(uint8_t h[44], uint32_t rate, uint16_t channels,
                      uint32_t data_bytes);

void riff_selftest(void);

#endif
