#!/usr/bin/env python3
"""mkwav.py - the sound milestone 16.29 checks itself against.

**THE FOUR WAVs THE DISTRIBUTION SHIPS ARE MICROSOFT'S**, so decision 9
keeps them out of this tree exactly as it keeps out CALC.EXE - and a
check for MCI cannot do without a file, because MCI opens an ELEMENT.
So this generates one, on the terms `mkfont.py` and `mkicon.py` are
held on: the artefact is the arithmetic that produces it, written out
here where anyone can see that every sample was computed rather than
extracted.

WHAT IT IS, and every number is chosen so that a check can assert it:

    11025 Hz, one channel, eight bits, exactly one second

so the length is 1000 in milliseconds, 11025 in bytes and 11025 in
samples - three numbers that are only all correct if the time
conversions are. Eight-bit mono at 11025 is also the shape RINGIN.WAV
and RINGOUT.WAV have, which is what the measurement said every file the
era shipped looks like.

**AND THE data CHUNK IS ODD-LENGTH ON PURPOSE.** 11025 is odd, so the
file carries the pad byte that two of the distribution's four have -
which means the trap riff.c is written about is in the artefact this
project generates as well as in the ones it measured.

The sound itself is a 440 Hz square wave at a quarter of full scale,
for the reason `snd_selftest` gives for its own tone: a sine needs a
table and the thing being checked is the transport rather than the
waveform. It fades out over the last eighth of a second so that
stopping does not click.
"""

import struct
import sys

RATE     = 11025
SECONDS  = 1
CHANNELS = 1
BITS     = 8
TONE_HZ  = 440
AMP      = 32          # a quarter of full scale, either side of 0x80


def samples():
    """One second of 440 Hz square wave, unsigned about 0x80.

    **EIGHT-BIT WAVE SAMPLES ARE UNSIGNED**, which is the one thing
    about the format that catches everybody: silence is 0x80 here and
    0x0000 in the sixteen-bit form. wave.c converts on the way to the
    mixer and its own check asserts the three values; this is the same
    fact from the other end.
    """
    n = RATE * SECONDS
    half = RATE // (TONE_HZ * 2)        # 12 samples at 11025 and 440
    out = bytearray(n)

    for i in range(n):
        # The last eighth of a second fades, so that a play which runs
        # to the end does not stop on a discontinuity.
        fade = 1.0
        tail = n // 8
        if i >= n - tail:
            fade = (n - i) / float(tail)

        v = AMP if (i // half) % 2 == 0 else -AMP
        out[i] = 128 + int(v * fade)

    return bytes(out)


def build():
    data = samples()
    assert len(data) == RATE * SECONDS, len(data)
    assert len(data) % 2 == 1, "the data chunk is meant to be odd-length"

    fmt = struct.pack('<HHIIHH',
                      1,                        # WAVE_FORMAT_PCM
                      CHANNELS,
                      RATE,
                      RATE * CHANNELS * (BITS // 8),
                      CHANNELS * (BITS // 8),
                      BITS)
    assert len(fmt) == 16

    body = b'WAVE'
    body += b'fmt ' + struct.pack('<I', len(fmt)) + fmt
    body += b'data' + struct.pack('<I', len(data)) + data
    # The pad byte an odd-length chunk is followed by, which its own
    # size does not count and the RIFF size does.
    body += b'\0'

    return b'RIFF' + struct.pack('<I', len(body)) + body


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else 'src/win16/check.wav'
    blob = build()

    with open(out, 'wb') as f:
        f.write(blob)

    print('mkwav: %s, %d bytes, %d Hz %d ch %d bit, %d samples'
          % (out, len(blob), RATE, CHANNELS, BITS, RATE * SECONDS))


if __name__ == '__main__':
    main()
