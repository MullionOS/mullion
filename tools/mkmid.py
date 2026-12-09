#!/usr/bin/env python3
"""
mkmid.py - the MIDI file milestone 29 checks itself against, into
src/win16/check.mid. MCI's sequencer cannot be checked without an
element, and the one the distribution ships, CANYON.MID, is Microsoft's -
so one is generated, on the terms mkwav.py made CHECK.WAV.

Format 1, three tracks, 96 ticks a quarter at 120 beats a minute, so a
quarter is 500 ms and an eighth 250:

    track 0   the tempo, 500000 microseconds a quarter
    track 1   channel 1, program 73 (a flute): C D E F G A B C in
              eighths, the last note off at tick 384 - 2000 ms
    track 2   channel 10: a bass drum (key 36) on every beat, 0 to 1500

So the sequence is exactly 2000 ms long, and a play of the first 500 ms
sounds five notes: three of the scale (at 0, 250 and 500) and two drums
(at 0 and 500).

    python3 tools/mkmid.py src/win16/check.mid
"""

import struct
import sys


def vlq(n):
    out = [n & 0x7F]
    n >>= 7
    while n:
        out.insert(0, 0x80 | (n & 0x7F))
        n >>= 7
    return bytes(out)


def track(events):
    """events: (absolute tick, bytes); returns an MTrk chunk."""
    body = b''
    last = 0
    for tick, data in sorted(events, key=lambda e: e[0]):
        body += vlq(tick - last) + data
        last = tick
    body += vlq(0) + b'\xFF\x2F\x00'
    return b'MTrk' + struct.pack('>I', len(body)) + body


def main(out):
    t0 = track([(0, b'\xFF\x51\x03\x07\xA1\x20')])
    scale = [60, 62, 64, 65, 67, 69, 71, 72]
    ev = [(0, b'\xC0\x49')]
    for i, n in enumerate(scale):
        ev.append((i * 48, bytes([0x90, n, 100])))
        ev.append((i * 48 + 48, bytes([0x80, n, 0])))
    t1 = track(ev)
    drums = []
    for beat in range(4):
        drums.append((beat * 96, bytes([0x99, 36, 110])))
        drums.append((beat * 96 + 24, bytes([0x89, 36, 0])))
    t2 = track(drums)
    head = b'MThd' + struct.pack('>IHHH', 6, 1, 3, 96)
    data = head + t0 + t1 + t2
    open(out, 'wb').write(data)
    print('mkmid: %d bytes, 3 tracks, 2000 ms, into %s' % (len(data), out))


if __name__ == '__main__':
    main(sys.argv[1] if len(sys.argv) > 1 else 'src/win16/check.mid')
