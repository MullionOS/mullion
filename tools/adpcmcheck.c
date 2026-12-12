/*
 * adpcmcheck.c - src/kernel/riff.c's Microsoft ADPCM decoder, checked on
 * the host against the file itself.
 *
 *   sh tools/adpcmcheck.sh FILE.WAV ...
 *
 * There is no second decoder on hand to compare with, and the format
 * supplies a better witness than one would: every block begins with the
 * last two samples of the ORIGINAL sound at that point, which the
 * encoder wrote, so a decoder that is right ends each block within a
 * step or two of where the next one says the sound was. A wrong sign, a
 * nibble taken in the wrong order or the wrong coefficient drifts by
 * thousands within a few blocks. Reported per file as the mean and worst
 * distance at the boundaries beside the sound's own mean level, which is
 * what says whether the distance is small.
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <stdint.h>

#include "riff.h"

int kprintf(const char *fmt, ...)
{
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vprintf(fmt, ap);
    va_end(ap);
    return n;
}

static int check(const char *path)
{
    FILE *f = fopen(path, "rb");
    long len;
    uint8_t *img;
    struct riff_wave w;
    int16_t *pcm;
    uint32_t n, got, b, blocks, per;
    double sum = 0, level = 0, stepmean = 0;
    int worst = 0, err;

    if (!f) { printf("%s: cannot open\n", path); return 1; }
    fseek(f, 0, SEEK_END);
    len = ftell(f);
    fseek(f, 0, SEEK_SET);
    img = malloc((size_t)len);
    if (!img || fread(img, 1, (size_t)len, f) != (size_t)len) return 1;
    fclose(f);

    err = riff_wave_parse(img, (uint32_t)len, &w);
    if (err != RIFF_OK) { printf("%s: %s\n", path, riff_error(err)); return 1; }
    if (w.format != RIFF_MS_ADPCM) { printf("%s: not MS ADPCM\n", path); return 0; }

    n = riff_adpcm_samples(&w);
    pcm = malloc(n * 2);
    got = riff_adpcm_decode(img, &w, pcm, n);
    per = (uint32_t)w.spb * w.channels;
    blocks = w.data_len / w.align;

    /* At each boundary: the decoded block's last sample on each channel
       against the next block's older seed, which is the original. */
    for (b = 0; b + 1 < blocks; b++) {
        const uint8_t *nb = img + w.data_off + (b + 1) * w.align;
        int c;

        for (c = 0; c < w.channels; c++) {
            int last = pcm[(b + 1) * per - w.channels + c];
            int seed = (int16_t)(nb[5 * w.channels + 2 * c] |
                                 (nb[5 * w.channels + 2 * c + 1] << 8));
            int d = abs(last - seed);

            sum += d;
            if (d > worst) worst = d;
        }
    }
    for (b = 0; b < got; b++) level += abs(pcm[b]);
    /* The yardstick: the decoded sound's own step between neighbours,
       since the two samples compared at a boundary are neighbours too. */
    {
        double step = 0;
        uint32_t i, m = 0;

        for (i = w.channels; i < got; i++)
            if ((i / w.channels) % w.spb) {
                step += abs(pcm[i] - pcm[i - w.channels]);
                m++;
            }
        stepmean = m ? step / m : 0;
    }

    printf("%s: %u ch %u Hz, %u blocks of %u samples, %u decoded of %u; "
           "boundary mean %.1f worst %d, neighbour step %.1f, level %.1f\n", path,
           w.channels, w.rate, blocks, w.spb, got, n,
           blocks > 1 ? sum / ((blocks - 1) * w.channels) : 0.0, worst,
           stepmean, got ? level / got : 0.0);
    free(pcm);
    free(img);
    /* A right decoder lands a neighbour's step from the original at every
       boundary - 1.07 to 1.15 times it on the disc's ten files - and the
       nibbles taken in the wrong order measured 2.3 to 5.7 times. */
    {
        double mean = blocks > 1 ? sum / ((blocks - 1) * w.channels) : 0.0;
        int ok = got == n && (blocks < 2 || mean <= 1.5 * stepmean);

        printf("  %s\n", ok ? "OK" : "WRONG");
        return ok ? 0 : 1;
    }
}

int main(int argc, char **argv)
{
    int i, bad = 0;

    riff_selftest();
    for (i = 1; i < argc; i++) bad |= check(argv[i]);
    return bad;
}
