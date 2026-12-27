#!/usr/bin/env python3
"""mkacpitest.py - the SSDT a self-test boot loads, milestone 40.

QEMU's firmware describes no battery, no AC adapter and no lid, so the
code that reads them could not run under it. This writes a table that
describes one of each, out of Names a self-check can change, and two
methods that change them and send the Notify a laptop's embedded
controller would:

    Scope (\\_SB) {
        Name (BSTV, Package (4) { 1, 1000, 6000, 11100 })   // _BST
        Name (PSRV, 0)                                       // on battery
        Name (LIDV, 1)                                       // lid open
        Device (BAT0) { _HID PNP0C0A, _UID 1, _STA 0x1F,
                        _BIF { mWh, 50000 design, 48000 full, ... },
                        Method (_BST) { Return (BSTV) } }
        Device (ADP0) { _HID "ACPI0003", Method (_PSR) { Return (PSRV) } }
        Device (LID0) { _HID PNP0C0D,   Method (_LID) { Return (LIDV) } }
        Method (TSET, 3) {      // state, remaining, AC
            BSTV[0] = Arg0; BSTV[2] = Arg1; PSRV = Arg2
            Notify (BAT0, 0x80); Notify (ADP0, 0x80) }
        Method (TLID, 1) { LIDV = Arg0; Notify (LID0, 0x80) }
    }

There is no ASL compiler here, so the AML is assembled by the few
functions below, from the ACPI specification's encoding - every byte is
something the table above says. ACPICA loading it and the self-check
reading it back are what check the assembly.

    python3 tools/mkacpitest.py > src/acpica/glue/pwrtest_gen.c
"""

import struct


def pkglen(body):
    """PkgLength, which counts its own bytes as well as the body's."""
    n = len(body)
    if n + 1 < 64:
        return bytes([n + 1]) + body
    for extra in (1, 2, 3):
        total = n + 1 + extra
        if total < (1 << (4 + 8 * extra)):
            lead = (extra << 6) | (total & 0x0F)
            rest = total >> 4
            out = bytes([lead]) + bytes((rest >> (8 * i)) & 0xFF
                                        for i in range(extra))
            return out + body
    raise ValueError("package too long")


def name(s):
    """A NameString: '\\_SB_' rooted, or one four-character segment."""
    if s.startswith("\\"):
        return b"\\" + name(s[1:])
    assert len(s) == 4, s
    return s.encode("ascii")


def integer(v):
    if v == 0:
        return b"\x00"
    if v == 1:
        return b"\x01"
    if v < 0x100:
        return b"\x0A" + bytes([v])
    if v < 0x10000:
        return b"\x0B" + struct.pack("<H", v)
    return b"\x0C" + struct.pack("<I", v)


def string(s):
    return b"\x0D" + s.encode("ascii") + b"\x00"


def eisaid(s):
    """EISAID("PNP0C0A"): three letters in five bits each, then four hex
    digits, stored as the big-endian value read little-endian."""
    v = ((ord(s[0]) - 64) << 10) | ((ord(s[1]) - 64) << 5) | (ord(s[2]) - 64)
    v = (v << 16) | int(s[3:], 16)
    return b"\x0C" + struct.pack(">I", v)


def package(*elems):
    return b"\x12" + pkglen(bytes([len(elems)]) + b"".join(elems))


def nameop(n, obj):
    return b"\x08" + name(n) + obj


def method(n, args, *body):
    return b"\x14" + pkglen(name(n) + bytes([args]) + b"".join(body))


def device(n, *body):
    return b"\x5B\x82" + pkglen(name(n) + b"".join(body))


def thermalzone(n, *body):
    return b"\x5B\x85" + pkglen(name(n) + b"".join(body))


def scope(n, *body):
    return b"\x10" + pkglen(name(n) + b"".join(body))


def ret(x):
    return b"\xA4" + x


def store(src, dst):
    return b"\x70" + src + dst


def index(obj, i):
    return b"\x88" + obj + i + b"\x00"


def notify(obj, v):
    return b"\x86" + obj + integer(v)


ARG = [bytes([0x68 + i]) for i in range(7)]


def table():
    body = scope(
        "\\_SB_",
        nameop("BSTV", package(integer(1), integer(1000), integer(6000),
                               integer(11100))),
        nameop("PSRV", integer(0)),
        nameop("LIDV", integer(1)),
        device(
            "BAT0",
            nameop("_HID", eisaid("PNP0C0A")),
            nameop("_UID", integer(1)),
            method("_STA", 0, ret(integer(0x1F))),
            nameop("_BIF", package(
                integer(0),          # power unit: mWh
                integer(50000),      # design capacity
                integer(48000),      # last full charge
                integer(1),          # rechargeable
                integer(11100),      # design voltage, mV
                integer(4800),       # warning: 10 per cent of full
                integer(2400),       # low: 5 per cent
                integer(100), integer(100),
                string("TEST"), string("1"), string("LION"),
                string("MULLION"))),
            method("_BST", 0, ret(name("BSTV")))),
        device(
            "ADP0",
            nameop("_HID", string("ACPI0003")),
            method("_PSR", 0, ret(name("PSRV")))),
        device(
            "LID0",
            nameop("_HID", eisaid("PNP0C0D")),
            method("_LID", 0, ret(name("LIDV")))),
        method("TSET", 3,
               store(ARG[0], index(name("BSTV"), integer(0))),
               store(ARG[1], index(name("BSTV"), integer(2))),
               store(ARG[2], name("PSRV")),
               notify(name("BAT0"), 0x80),
               notify(name("ADP0"), 0x80)),
        method("TLID", 1,
               store(ARG[0], name("LIDV")),
               notify(name("LID0"), 0x80)),
        # 3132 tenths of a kelvin is 40.0 degrees Celsius
        thermalzone("TZ00", method("_TMP", 0, ret(integer(3132)))),
    )
    hdr = bytearray(36)
    hdr[0:4] = b"SSDT"
    struct.pack_into("<I", hdr, 4, 36 + len(body))
    hdr[8] = 2
    hdr[10:16] = b"MULLIO"
    hdr[16:24] = b"PWRTEST "
    struct.pack_into("<I", hdr, 24, 1)
    hdr[28:32] = b"MULL"
    struct.pack_into("<I", hdr, 32, 1)
    t = bytes(hdr) + body
    hdr[9] = (-sum(t)) & 0xFF
    return bytes(hdr) + body


def main():
    t = table()
    assert sum(t) & 0xFF == 0
    print("/* GENERATED by tools/mkacpitest.py - do not hand-edit. The SSDT")
    print("   a self-test boot loads: a battery, an AC adapter, a lid and a")
    print("   thermal zone. */")
    print()
    print("const unsigned char g_pwrtest_ssdt[%d] = {" % len(t))
    for i in range(0, len(t), 12):
        print("    " + " ".join("0x%02x," % b for b in t[i:i + 12]))
    print("};")


if __name__ == "__main__":
    main()
