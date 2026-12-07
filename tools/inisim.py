#!/usr/bin/env python3
"""The profile_write this project had until 16.41, on the host, so that
what it does to a file over hundreds of rewrites can be watched rather
than reasoned about.

Three readings of the damage that writer had done came first and all
three were wrong, one of them committed - and none of them could be
settled by looking harder at the file on the disk, because the guest has
been writing to it since the generator gained a WIN.INI. This answered
it in twenty minutes: **it loses nothing at either of the caps this file
has had.** At 8192 it is REFUSED after thirty-one boots and at 65536 it
settles at 9139 bytes of mostly carriage returns.

The caps are arguments because they changed: FILE_MAX and OUT_MAX were
8192 from 16.6 and 16.23 until 16.33 raised both to 65536, and LINE_MAX
has been 256 throughout.

This is a transcription of the code as 16.40 left it and of nothing
else: the line walk that keeps the CR of a CRLF, the skip past an
overlong line, the trim on a copy, the put that stops one short of its
maximum, and the overflow refusal after it.

    python3 tools/inisim.py WIN.INI 8192 8192 400
"""
import sys

LINE_MAX = 256


def trim(s):
    return s.strip(b" \t\r\n")


def write(data, section, key, value, file_max, out_max):
    """Returns (new_data, refused)."""
    buf = data[:file_max - 1]           # load(): a silent short read
    out = bytearray()
    in_section = done = seen = False

    def put(s):
        for ch in s:
            if len(out) < out_max - 1:
                out.append(ch)

    p = 0
    n = len(buf)
    while p < n:
        line = bytearray()
        while p < n and buf[p] != 0x0A and len(line) < LINE_MAX - 1:
            line.append(buf[p])
            p += 1
        while p < n and buf[p] != 0x0A:     # the rest of an overlong line
            p += 1
        if p < n:
            p += 1
        t = trim(bytes(line))

        if t and t[0:1] == b'[':
            e = t.find(b']')
            if e < 0:
                e = len(t)
            if in_section and not done and key:
                put(key); put(b'='); put(value); put(b'\r\n')
                done = True
            in_section = t[1:e].upper() == section.upper()
            if in_section:
                seen = True
        elif in_section and t and t[0:1] != b';':
            e = t.find(b'=')
            if e < 0:
                e = len(t)
            if key and t[:e].upper() == key.upper():
                if value is not None:
                    put(key); put(b'='); put(value); put(b'\r\n')
                done = True
                continue
        put(bytes(line))                    # WITH its carriage return
        put(b'\r\n')                        # and a fresh one appended

    if not done and key:
        if not seen:
            put(b'['); put(section); put(b']\r\n')
        put(key); put(b'='); put(value); put(b'\r\n')

    if len(out) >= out_max - 1:
        return data, True
    return bytes(out), False


def sections(d):
    return [l for l in d.replace(b'\r', b'').split(b'\n')
            if l.startswith(b'[')]


def main():
    path = sys.argv[1]
    file_max = int(sys.argv[2])
    out_max = int(sys.argv[3])
    rounds = int(sys.argv[4])

    d = open(path, 'rb').read()
    print('start %5d bytes  %d sections  %d lines'
          % (len(d), len(sections(d)), d.count(b'\n')))
    start = sections(d)

    for i in range(1, rounds + 1):
        # What one boot of this kernel actually writes, read off the diff
        # between a freshly generated WIN.INI and the same file after one
        # boot: seven keys, four of them in sections the programs create.
        for sec, k, v in ((b'extensions', b'trm', b'terminal.exe ^.trm'),
                          (b'extensions', b'bmp', b'pbrush.exe ^.bmp'),
                          (b'extensions', b'pcx', b'pbrush.exe ^.pcx'),
                          (b'RegEdit', b'width', b'200'),
                          (b'RegEdit', b'height', b'517'),
                          (b'Terminal', b'Port', b'COM2'),
                          (b'Cardfile', b'ValidateFileWrite', b'1')):
            d, refused = write(d, sec, k, v, file_max, out_max)
            if refused:
                print('round %d: REFUSED at %d bytes' % (i, len(d)))
                return
        if i in (1, 2, 5, 10, 50, 100, 200, 250, 255, 300, 400, 600, 1000) \
           or i == rounds:
            now = sections(d)
            lost = [s for s in start if s not in now]
            print('round %4d  %5d bytes  %2d lines  lost %s'
                  % (i, len(d), d.count(b'\n'),
                     b' '.join(lost).decode() or '-'))


main()
