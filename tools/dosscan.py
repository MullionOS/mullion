#!/usr/bin/env python3
"""
dosscan.py - what kind of DOS program each file is, and what it asks for.

Milestone 18.2. CLAUDE.md's "DOS programs" separates three wants, and
which of the last two a catalogue of games falls in decides whether
18.3 and 18.4 are one milestone or two:

  - REAL MODE, which this kernel cannot execute natively (long mode has
    no V86) and 18.4 would interpret;
  - a 32-BIT EXTENDER payload - LE or LX behind DOS/4GW, PMODE/W or
    DOS/32A, COFF behind DJGPP's go32 stub, P3 behind Phar Lap - which
    compatibility mode runs natively once something here is the
    extender, which is 18.3;
  - and the in-between that is neither: a 16-bit DOS extender (Rational
    DOS/16M, Phar Lap 286) runs 16-bit protected-mode code, which this
    kernel runs too, through a different loader.

How a file is classified, in the order it is asked:

  1. Not MZ: a .COM if it is named so (real mode by definition), else
     "unknown".
  2. A new-format header at e_lfanew - NE is Windows, PE is Win32, LE
     and LX are a 32-bit extender payload or an OS/2 or VxD image, W3
     and W4 are a VxD container. e_lfanew is only believed when it lands
     inside the file on a recognised signature, because a real-mode
     program's word at 0x3C is whatever its code happens to be.
  3. A payload APPENDED after the real-mode image - the stub's own
     length is e_cp and e_cblp - carrying LE, LX, COFF (0x014C), P3 or
     "MP" (Phar Lap). A bound DOS/4GW program finds its LE this way when
     e_lfanew was left at zero.
  4. Otherwise real mode, with a note if the image is compressed - LZEXE,
     PKLITE, EXEPACK - because a packed image hides its INT instructions
     from step 5 and its tally is then the unpacker's.

The extender is NAMED from strings in the stub: DOS/4G, PMODE/W,
DOS/32A, CWSDPMI and go32, Phar Lap, DOS/16M.

**AND THE INT TALLY IS A STATIC SCAN, SO IT IS AN UPPER BOUND ON WHAT
EXISTS AND A LOWER BOUND ON NOTHING.** Every `CD xx` in the code image
is counted, which finds data bytes that happen to be 0xCD as well as
real instructions, and misses every interrupt reached through a
computed vector or a far call to a saved one. For INT 21h the function
is read from a `B4 xx` (mov ah) within the six bytes before it, for
INT 31h the DPMI function from a `B8 lo hi` (mov ax), and for INT 10h a
mode set from `B8 xx 00` (mov ax) or `B0 xx` with `B4 00`.
That is enough to say which SERVICES a set of programs touches, which
is the question; it is not enough to say how often.

Usage:
    python3 tools/dosscan.py FILE_OR_DIR [...]
    python3 tools/dosscan.py --each FILE_OR_DIR [...]

The summary is per class and per extender, then the union of INT
vectors and INT 21h functions across the real-mode set and across the
extender set separately - because what 18.4 owes is the first and what
18.3 owes is the second. --each adds one line per file.
"""

import os
import struct
import sys
from collections import Counter

EXTENDERS = [
    (b"DOS/4G", "DOS/4GW"),
    (b"DOS4GW", "DOS/4GW"),
    (b"PMODE/W", "PMODE/W"),
    (b"DOS/32A", "DOS/32A"),
    (b"CWSDPMI", "DJGPP (CWSDPMI)"),
    (b"go32stub", "DJGPP (go32)"),
    (b"Phar Lap", "Phar Lap"),
    (b"PHARLAP", "Phar Lap"),
    (b"DOS/16M", "DOS/16M"),
    (b"Rational Systems", "DOS/16M"),
    (b"CauseWay", "CauseWay"),
    (b"WDOSX", "WDOSX"),
    (b"EOS", None),             # too short to trust on its own
]

PACKERS = [
    (b"LZ91", "LZEXE"), (b"LZ09", "LZEXE"),
    (b"PKLITE", "PKLITE"), (b"PKlite", "PKLITE"),
    (b"diet", "DIET"),
]

INT_NAMES = {
    0x10: "video", 0x11: "equipment", 0x12: "memory size", 0x13: "disk",
    0x14: "serial", 0x15: "system", 0x16: "keyboard", 0x17: "printer",
    0x1A: "clock", 0x20: "terminate", 0x21: "DOS", 0x25: "abs read",
    0x26: "abs write", 0x27: "TSR", 0x2F: "multiplex", 0x31: "DPMI",
    0x33: "mouse", 0x67: "EMS",
}


def files_of(args):
    for a in args:
        if os.path.isdir(a):
            for root, _, names in os.walk(a):
                for n in sorted(names):
                    if n.upper().endswith((".EXE", ".COM", ".OVL", ".DAT")):
                        yield os.path.join(root, n)
        else:
            yield a


def stub_length(d):
    """The real-mode image's length in the file, from e_cp and e_cblp."""
    cblp, cp = struct.unpack_from("<HH", d, 2)
    if cp == 0:
        return len(d)
    n = (cp - 1) * 512 + (cblp if cblp else 512)
    return min(n, len(d))


def le_kind(d, at):
    """
    What an LE or LX module says it is, from its module flags at +0x10.

    **AN LE FILE IS NOT NECESSARILY AN EXTENDER PROGRAM.** The control
    run over the 3.11 media found EMM386.EXE and SMARTDRV.EXE as LE files
    with no extender named - both carry a virtual device driver, which is
    module type 0x28000. A DOS/4GW program is type 0.
    """
    if at + 0x14 > len(d):
        return "program"
    flags = struct.unpack_from("<I", d, at + 0x10)[0] & 0x38000
    return {0x00000: "program", 0x08000: "library",
            0x18000: "library", 0x20000: "device driver",
            0x28000: "VxD"}.get(flags, "program")


def name_of(d, table):
    for pat, name in table:
        if name and pat in d:
            return name
    return None


def int_tally(code):
    """Every CD xx, the AH before an INT 21h, and INT 10h mode sets."""
    ints = Counter()
    dos = Counter()
    modes = Counter()
    dpmi = Counter()
    for i in range(len(code) - 1):
        if code[i] != 0xCD:
            continue
        v = code[i + 1]
        ints[v] += 1
        back = code[max(0, i - 6):i]
        if v == 0x21:
            j = back.rfind(b"\xb4")
            if j >= 0 and j + 1 < len(back):
                dos[back[j + 1]] += 1
        elif v == 0x31:
            j = back.rfind(b"\xb8")
            if j >= 0 and j + 2 < len(back):
                dpmi[back[j + 1] | back[j + 2] << 8] += 1
        elif v == 0x10:
            j = back.rfind(b"\xb8")
            if j >= 0 and j + 2 < len(back) and back[j + 2] == 0:
                modes[back[j + 1]] += 1
            else:
                j = back.rfind(b"\xb0")
                if j >= 0 and j + 1 < len(back) and b"\xb4\x00" in back:
                    modes[back[j + 1]] += 1
    return ints, dos, modes, dpmi


# The hardware a game reaches past the BIOS, grouped by what would have
# to be trapped and answered for it. 0x388 is the AdLib, and the Sound
# Blaster's base is 0x220 or 0x240 with registers at +6, +A, +C and +E.
PORT_GROUPS = [
    ("VGA registers", {0x3C0, 0x3C4, 0x3C5, 0x3C7, 0x3C8, 0x3C9, 0x3CE,
                       0x3CF, 0x3D4, 0x3D5, 0x3DA}),
    ("PIT", {0x40, 0x41, 0x42, 0x43}),
    ("PIC", {0x20, 0x21, 0xA0, 0xA1}),
    ("keyboard controller", {0x60, 0x61, 0x64}),
    ("AdLib", {0x388, 0x389}),
    ("Sound Blaster", {b + r for b in (0x220, 0x240)
                       for r in (0x6, 0xA, 0xC, 0xE)}),
]
# **THE DMA CONTROLLER IS NOT IN THIS LIST ON PURPOSE.** It was, and the
# control run put it in twelve of the media's thirteen DOS tools even with
# two distinct ports required: an immediate `in` or `out` to 0x00-0x0F is
# two bytes that any binary contains by chance. A reading the control
# cannot tell from noise is not a reading.


def port_tally(code):
    """
    Which port groups a program names, read from `mov dx, imm16` and from
    `in`/`out` with an immediate port. A program that computes the port
    from a configured base - which is how a Sound Blaster driver finds
    0x22C from BLASTER=A220 - is missed, so a group that is absent is
    not evidence of anything; one that is present is.
    """
    seen = {}
    for i in range(len(code) - 2):
        b = code[i]
        if b == 0xBA:
            port = code[i + 1] | code[i + 2] << 8
            # A port below 0x100 is reached with an immediate `out` and
            # loading one into DX is far more often a small constant.
            if port < 0x100:
                continue
        elif b in (0xE4, 0xE5, 0xE6, 0xE7):
            port = code[i + 1]
        else:
            continue
        for name, ports in PORT_GROUPS:
            if port in ports:
                seen.setdefault(name, set()).add(port)
                break
    # **ONE PORT NAMED ONCE IS USUALLY A DATA BYTE.** The control run over
    # the 3.11 media had all thirteen of its DOS tools "touching" the DMA
    # controller and EXPAND.EXE programming the PIT, because 0xE4 to 0xE7
    # are ordinary bytes. A group counts when a file names two DIFFERENT
    # ports in it, which a real driver for the device always does.
    return Counter({n: len(p) for n, p in seen.items() if len(p) >= 2})


def ne_modules(d, ne):
    """The module names an NE imports from: its module reference table
    (count at +0x1E, offset at +0x28) holds offsets into its imported
    names table (+0x2A), each a length-prefixed string."""
    try:
        count = struct.unpack_from("<H", d, ne + 0x1E)[0]
        mref = ne + struct.unpack_from("<H", d, ne + 0x28)[0]
        names = ne + struct.unpack_from("<H", d, ne + 0x2A)[0]
        out = []
        for i in range(count):
            o = names + struct.unpack_from("<H", d, mref + 2 * i)[0]
            out.append(d[o + 1:o + 1 + d[o]].decode("latin-1").upper())
        return out
    except (struct.error, IndexError):
        return []


def classify(path):
    d = open(path, "rb").read()
    base = os.path.basename(path).upper()
    info = {"path": path, "size": len(d), "note": ""}

    if len(d) < 2 or d[:2] not in (b"MZ", b"ZM"):
        if base.endswith(".COM") and d:
            info["cls"] = "real mode"
            info["fmt"] = "COM"
            info["code"] = d
            return info
        info["cls"] = "unknown"
        info["fmt"] = "-"
        info["code"] = b""
        return info

    hdr = struct.unpack_from("<H", d, 8)[0] * 16
    stub = stub_length(d)
    info["code"] = d[hdr:stub]

    lfanew = struct.unpack_from("<I", d, 0x3C)[0] if len(d) >= 0x40 else 0
    sig = d[lfanew:lfanew + 2] if 0x40 <= lfanew < len(d) - 2 else b""
    ext = name_of(d[:max(stub, 4096)], EXTENDERS)

    if sig == b"NE":
        # **AN NE IS NOT ALWAYS WINDOWS.** Borland Pascal 7's protected
        # mode programs are NE modules too - Jazz Jackrabbit is one - run
        # by a real-mode "16STUB" that loads DPMI16BI and RTM, and their
        # imports name RTM where a Windows program's never do.
        info["fmt"] = "NE"
        if "RTM" in ne_modules(d, lfanew):
            info["cls"], info["ext"] = "16-bit extender", "Borland RTM"
        else:
            info["cls"] = "Windows"
        return info
    if sig == b"PE":
        info["cls"], info["fmt"] = "Win32", "PE"
        return info
    if sig in (b"W3", b"W4"):
        info["cls"], info["fmt"] = "VxD container", sig.decode()
        return info
    if sig in (b"LE", b"LX"):
        info["fmt"] = sig.decode()
        info["code"] = d[lfanew:]
        kind = le_kind(d, lfanew)
        if kind != "program":
            info["cls"] = kind
            return info
        info["cls"] = "32-bit extender" if ext or sig == b"LE" else "OS/2"
        info["ext"] = ext or "unnamed stub"
        return info

    # **A BOUND EXTENDER PROGRAM IS A CHAIN OF IMAGES, NOT A STUB AND A
    # PAYLOAD.** DOOM.EXE is a real-mode stub, then DOS/4GW itself - a
    # second MZ of a quarter of a megabyte - and only then the LE. The
    # first version of this looked one image past the stub, found the
    # extender's MZ, and called DOOM real mode with an overlay. So each
    # MZ in the chain is stepped over by its own e_cp and e_cblp until
    # something that is not an MZ is reached.
    at, hops = stub, 0
    while hops < 8 and d[at:at + 2] == b"MZ" and at + 0x40 <= len(d):
        inner_lfanew = struct.unpack_from("<I", d, at + 0x3C)[0]
        isig = d[at + inner_lfanew:at + inner_lfanew + 2] \
            if 0x40 <= inner_lfanew < len(d) - at - 2 else b""
        if isig in (b"LE", b"LX"):
            at += inner_lfanew
            break
        nxt = at + stub_length(d[at:])
        if nxt <= at:
            break
        at, hops = nxt, hops + 1

    if at > stub:
        # Past at least one bound image, so the extender's own strings are
        # in the file rather than in the first stub: name it from them.
        ext = ext or name_of(d[:at + 4096], EXTENDERS)

    # **AND RATIONAL'S BOUND IMAGES ARE NOT MZ AT ALL.** DOOM.EXE and
    # Descent's DCNTSHR.EXE carry, after the stub, a chain of "BW" headers -
    # the DOS/16M format DOS/4GW grew out of - and the LE is somewhere
    # inside it, at 0x27ACC in DOOM's case. Rather than parse a format no
    # document on hand describes, an extender named in the stub licenses
    # a SEARCH for the LE signature, accepted only where the byte and word
    # order are zero and the CPU field names a 286, 386 or 486.
    if ext and d[at:at + 2] not in (b"LE", b"LX"):
        for sig in (b"LE\x00\x00", b"LX\x00\x00"):
            k = d.find(sig, stub)
            while k >= 0:
                cpu = struct.unpack_from("<H", d, k + 8)[0] \
                    if k + 10 <= len(d) else 0
                if 1 <= cpu <= 3:
                    at = k
                    break
                k = d.find(sig, k + 1)
            if d[at:at + 2] in (b"LE", b"LX"):
                break

    tail = d[at:at + 4]
    for magic, fmt in ((b"LE", "LE"), (b"LX", "LX"), (b"\x4c\x01", "COFF"),
                       (b"P3", "P3"), (b"MP", "MP")):
        if tail[:2] == magic:
            if fmt in ("LE", "LX") and le_kind(d, at) != "program":
                break
            info["cls"] = ("16-bit extender" if ext == "DOS/16M"
                           or fmt == "MP" else "32-bit extender")
            info["fmt"] = fmt
            info["ext"] = ext or "unnamed stub"
            info["code"] = d[at:]
            return info

    if ext == "DOS/16M":
        info["cls"], info["fmt"], info["ext"] = "16-bit extender", "MZ", ext
        return info

    info["cls"], info["fmt"] = "real mode", "MZ"
    packer = name_of(d[:hdr + 256], PACKERS)
    if not packer and d[hdr:stub][-2:] == b"RB":
        packer = "EXEPACK"
    if packer:
        info["note"] = "packed: " + packer
        if packer == "LZEXE" and d[0x1C:0x20] == b"LZ91":
            out = unlzexe91(d[hdr:stub])
            if out:
                info["code"] = out
                info["note"] += ", unpacked %d bytes" % len(out)
    if stub < len(d) - 512:
        info["note"] = (info["note"] + "; " if info["note"] else "") + \
            "overlay %d bytes" % (len(d) - stub)
    return info


def unlzexe91(img, limit=1 << 20):
    """
    The program LZEXE 0.91 packed, so that its INT tally is its own.

    **EVERY REAL-MODE GAME IN THE FIRST SET WAS PACKED**, Wolfenstein 3D
    and Keen 1 both, so their tally was LZEXE's unpacker - a few dozen
    bytes that call nothing. The format is the documented one: the packed
    stream starts at the load image and is a bit stream of 16-bit words,
    least significant bit first, interleaved with bytes.

        1          a literal byte
        0 0 b b    a short copy: length bb + 2, distance a byte - 256
        0 1        a long copy: two bytes give a 13-bit negative distance
                   and a 3-bit length + 2; a length field of 0 takes the
                   length from a further byte, + 1, where 0 ends the
                   stream and 1 marks a segment boundary and copies
                   nothing

    The relocations are not rebuilt, because nothing here executes the
    result: the INT scan needs the instructions, not a runnable program.
    A malformed stream answers None rather than half a program.
    """
    pos = 0
    out = bytearray()
    bits = 0
    nbits = 0

    def byte():
        nonlocal pos
        if pos >= len(img):
            raise ValueError
        b = img[pos]
        pos += 1
        return b

    # **THE NEXT FLAG WORD IS READ THE MOMENT THE SIXTEENTH BIT IS USED**,
    # before any byte that follows it in the stream. Read lazily - at the
    # next request for a bit - it lands after that byte instead, and the
    # first version of this decoded twenty-four bytes of Keen 1 correctly
    # and then a copy from before the start of the output.
    def bit():
        nonlocal bits, nbits
        b = bits & 1
        bits >>= 1
        nbits -= 1
        if nbits == 0:
            bits = byte() | (byte() << 8)
            nbits = 16
        return b

    try:
        bits = byte() | (byte() << 8)
        nbits = 16
        while len(out) < limit:
            if bit():
                out.append(byte())
                continue
            if not bit():
                length = (bit() << 1 | bit()) + 2
                dist = byte() - 256
            else:
                lo, hi = byte(), byte()
                dist = (lo | ((hi & 0xF8) << 5) | 0xE000) - 0x10000
                length = hi & 7
                if length:
                    length += 2
                else:
                    length = byte()
                    if length == 0:
                        return bytes(out)
                    if length == 1:
                        continue
                    length += 1
            start = len(out) + dist
            if start < 0:
                return None
            for k in range(length):
                out.append(out[start + k])
    except (ValueError, IndexError):
        return None
    return None


def main(argv):
    each = "--each" in argv
    args = [a for a in argv if a != "--each"]
    if not args:
        print(__doc__.strip().splitlines()[0])
        print("usage: dosscan.py [--each] FILE_OR_DIR ...")
        return 2

    items = [classify(p) for p in files_of(args)]
    if not items:
        print("dosscan: no files")
        return 1

    classes = Counter(i["cls"] for i in items)
    exts = Counter(i.get("ext") for i in items if i.get("ext"))
    groups = {"real mode": [], "extender": []}

    if each:
        for i in items:
            print("%-28s %-16s %-5s %-16s %s" % (
                os.path.basename(i["path"]), i["cls"], i["fmt"],
                i.get("ext", ""), i["note"]))
        print()

    print("%d files" % len(items))
    for c, n in classes.most_common():
        print("  %-18s %4d" % (c, n))
    if exts:
        print("extenders:")
        for e, n in exts.most_common():
            print("  %-18s %4d" % (e, n))

    for i in items:
        if i["cls"] == "real mode":
            groups["real mode"].append(i)
        elif i["cls"].endswith("extender"):
            groups["extender"].append(i)

    for g, members in groups.items():
        if not members:
            continue
        ints, dos, modes, dpmi = Counter(), Counter(), Counter(), Counter()
        users = Counter()
        port_users = Counter()
        for i in members:
            a, b, m, x = int_tally(i["code"])
            ints.update(a)
            dos.update(b)
            modes.update(m)
            dpmi.update(x)
            for v in a:
                users[v] += 1
            for name in port_tally(i["code"]):
                port_users[name] += 1
        print()
        print("%s: %d files, INT vectors by how many files use them" %
              (g, len(members)))
        # Only the vectors that name a service. Every other `CD xx` is
        # shown as a count, because a static scan finds 0xCD in data and
        # a list of thirty vectors nobody calls reads like a finding.
        named = [(v, n) for v, n in users.items() if v in INT_NAMES]
        for v, n in sorted(named, key=lambda x: (-x[1], x[0])):
            print("  INT %02Xh %-12s %4d files %6d sites" %
                  (v, INT_NAMES[v], n, ints[v]))
        other = [v for v in users if v not in INT_NAMES]
        if other:
            print("  and %d other vectors, %d sites - mostly 0xCD in data" %
                  (len(other), sum(ints[v] for v in other)))
        if dos:
            print("  INT 21h functions read from a mov ah: " + ", ".join(
                "%02Xh" % f for f in sorted(dos)))
        if dpmi:
            print("  INT 31h functions read from a mov ax: " + ", ".join(
                "%04Xh" % f for f in sorted(dpmi)))
        if modes:
            print("  INT 10h mode sets read from a mov ax: " + ", ".join(
                "%02Xh" % m for m in sorted(modes)))
        for name, n in port_users.most_common():
            print("  ports: %-20s %4d files" % (name, n))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
