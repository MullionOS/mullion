#!/usr/bin/env python3
"""mkavi.py - the film milestone 32 checks the AVIVideo device against.

**THE ONE FILM ON HAND IS MICROSOFT'S** - Office 4.3's SAMPLE.AVI - so
decision 9 keeps it out of this tree, and the device cannot be checked
without an element. So this writes one, on the terms mkwav.py writes
CHECK.WAV: the artefact is the arithmetic that produces it.

WHAT IT IS, every number chosen so that a check can assert it:

    32 by 24, six frames at ten a second, uncompressed 16-bit 5-5-5,
    with 0.6 seconds of 11025 Hz eight-bit mono sound

so the length is 6 in frames and 600 in milliseconds, a frame is 1102.5
bytes of sound - which makes frame 4 exactly 4410 bytes in - and each
frame is one flat colour worked out from its number:

    red = 5k, green = 31 - 4k, blue = 3k + 2   (five bits each)

which the check widens to eight bits the way the decoder must, by
repeating the top bits, and reads back through MCI_UPDATE.

Each frame and its sound sit in a `rec ` list, which is how a film was
laid out for a CD and what the reader has to step into; there is an
`idx1` as there always was, which the reader does not need.

Run by hand - `make avi` - and the .avi is checked in, so a machine
without python still builds.
"""
import struct
import sys

W, H, FRAMES, USEC = 32, 24, 6, 100000
RATE = 11025


def colour(k):
    return ((5 * k) << 10) | ((31 - 4 * k) << 5) | (3 * k + 2)


def chunk(cid, body):
    pad = b'\0' if len(body) & 1 else b''
    return cid + struct.pack('<I', len(body)) + body + pad


def lst(kind, body):
    return b'LIST' + struct.pack('<I', len(body) + 4) + kind + body


def main(out):
    stride = ((W * 16 + 31) // 32) * 4
    sound = bytes(0xC0 if (i // 13) & 1 else 0x40
                  for i in range(RATE * FRAMES * USEC // 1000000))
    per = len(sound) / FRAMES

    avih = struct.pack('<10I', USEC, 0, 0, 0x10, FRAMES, 0, 2, 0, W, H) \
        + b'\0' * 16
    vstrh = b'vids' + b'\0\0\0\0' + struct.pack(
        '<IHHIIIIIIIIhhhh', 0, 0, 0, 0, 1, 10, 0, FRAMES, 0, 0xFFFFFFFF, 0,
        0, 0, W, H)
    vstrf = struct.pack('<IiiHHIIiiII', 40, W, H, 1, 16, 0, stride * H,
                        0, 0, 0, 0)
    astrh = b'auds' + b'\0\0\0\0' + struct.pack(
        '<IHHIIIIIIIIhhhh', 0, 0, 0, 0, 1, RATE, 0, len(sound), 0,
        0xFFFFFFFF, 1, 0, 0, 0, 0)
    astrf = struct.pack('<HHIIHH', 1, 1, RATE, RATE, 1, 8)
    hdrl = lst(b'hdrl', chunk(b'avih', avih)
               + lst(b'strl', chunk(b'strh', vstrh) + chunk(b'strf', vstrf))
               + lst(b'strl', chunk(b'strh', astrh) + chunk(b'strf', astrf)))

    movi = b''
    idx = b''
    for k in range(FRAMES):
        px = struct.pack('<H', colour(k)) * W
        frame = (px + b'\0' * (stride - 2 * W)) * H
        a = sound[round(k * per):round((k + 1) * per)]
        off = len(movi) + 4
        rec = chunk(b'00db', frame) + chunk(b'01wb', a)
        idx += b'00db' + struct.pack('<III', 0x10, off + 12, len(frame))
        movi += lst(b'rec ', rec)
    body = b'AVI ' + hdrl + lst(b'movi', movi) + chunk(b'idx1', idx)
    data = b'RIFF' + struct.pack('<I', len(body)) + body
    open(out, 'wb').write(data)
    print('%s: %d bytes, %d frames of %dx%d, %d bytes of sound'
          % (out, len(data), FRAMES, W, H, len(sound)))


if __name__ == '__main__':
    main(sys.argv[1] if len(sys.argv) > 1 else 'src/win16/check.avi')
