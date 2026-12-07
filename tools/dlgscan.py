#!/usr/bin/env python3
"""dlgscan.py - what a dialog is actually made of.

tools/neimports.py counts ENTRY POINTS, and milestone 16.15 ended by
recording for the third time that counting entry points measures the
width of an interface rather than the depth of the work. This measures
something else: what CONTROLS the shipped applications put in their
dialogs, and which styles those controls ask for.

It reads every RT_DIALOG resource out of an NE binary and walks the
template the way src/kernel/dialog.c does, counting the predefined
classes by the one byte that names them. Which classes a dialog manager
must provide is a fact about these files rather than a judgement, and
this is how to read it off:

    python3 tools/dlgscan.py /path/to/*.EXE

And since milestone 17.3, the other question - not what classes a
dialog manager must provide, but WHERE ONE FILE'S CONTROLS ARE, which
is what reproducing a dialog needs:

    python3 tools/dlgscan.py --dump /path/to/CALC.EXE

That is the mode milestone 17 wants. Calculator's keypad is a DIALOG
template, so its layout is data in the file rather than something to
remember - and the aggregate below cannot see a single position.

The style tables at the bottom are what settled milestone 16.16's scope.
LBS_MULTIPLESEL is two controls out of fifty-nine, which is a decision
the documentation alone would have got wrong - the SDK gives single and
multiple selection equal weight.

None of the binaries are in this repository. See "What a whole desktop
wants" in CLAUDE.md for the terms.
"""
import struct, sys, os, collections

PRE = {0x80: "BUTTON", 0x81: "EDIT", 0x82: "STATIC",
       0x83: "LISTBOX", 0x84: "SCROLLBAR", 0x85: "COMBOBOX"}


def u16(b, o):
    return struct.unpack_from("<H", b, o)[0]


def u32(b, o):
    return struct.unpack_from("<I", b, o)[0]


def nameord(b, o):
    """A resource-style name: 0xFF then a word, or a NUL string."""
    if b[o] == 0xFF:
        return o + 3
    while o < len(b) and b[o]:
        o += 1
    return o + 1


def zstr(b, o):
    s = o
    while o < len(b) and b[o]:
        o += 1
    return b[s:o].decode("latin-1"), o + 1


def dialogs(path):
    d = open(path, "rb").read()
    if d[:2] != b"MZ":
        return
    ne = u32(d, 0x3C)
    if d[ne:ne + 2] != b"NE":
        return
    rt = ne + u16(d, ne + 0x24)
    shift = u16(d, rt)
    p = rt + 2
    while True:
        tid = u16(d, p)
        if tid == 0:
            break
        count = u16(d, p + 2)
        p += 8
        for _ in range(count):
            off = u16(d, p) << shift
            ln = u16(d, p + 2) << shift
            if tid == (0x8000 | 5):
                yield d[off:off + ln]
            p += 12


STYLES = []

LBS = [(0x0001, "LBS_NOTIFY"), (0x0002, "LBS_SORT"),
       (0x0004, "LBS_NOREDRAW"), (0x0008, "LBS_MULTIPLESEL"),
       (0x0010, "LBS_OWNERDRAWFIXED"), (0x0020, "LBS_OWNERDRAWVARIABLE"),
       (0x0040, "LBS_HASSTRINGS"), (0x0080, "LBS_USETABSTOPS"),
       (0x0100, "LBS_NOINTEGRALHEIGHT"), (0x0200, "LBS_MULTICOLUMN"),
       (0x0400, "LBS_WANTKEYBOARDINPUT"), (0x0800, "LBS_EXTENDEDSEL"),
       (0x1000, "LBS_DISABLENOSCROLL"),
       (0x00200000, "WS_VSCROLL"), (0x00100000, "WS_HSCROLL"),
       (0x00800000, "WS_BORDER"), (0x00010000, "WS_TABSTOP")]

ES = [(0x0001, "ES_CENTER"), (0x0002, "ES_RIGHT"),
      (0x0004, "ES_MULTILINE"), (0x0008, "ES_UPPERCASE"),
      (0x0010, "ES_LOWERCASE"), (0x0020, "ES_PASSWORD"),
      (0x0040, "ES_AUTOVSCROLL"), (0x0080, "ES_AUTOHSCROLL"),
      (0x0100, "ES_NOHIDESEL"), (0x0400, "ES_OEMCONVERT"),
      (0x0800, "ES_READONLY"), (0x1000, "ES_WANTRETURN"),
      (0x00200000, "WS_VSCROLL"), (0x00100000, "WS_HSCROLL"),
      (0x00800000, "WS_BORDER"), (0x00010000, "WS_TABSTOP")]

#
# The scroll bar's styles are the one set where the SAME BIT means
# different things depending on which way the bar runs: 2 is top on a
# horizontal bar and left on a vertical one, 4 is bottom and right. So
# they are counted as an orientation and an alignment rather than as
# named flags, which is what milestone 16.32 needed to know - and what
# it found is that not one of the thirty-three SCROLLBAR controls in the
# shipped distribution asks for a size box.
#
#
# A STATIC's low nibble is its TYPE and the bits above it are styles -
# the same type-like overload `BS_`, `SS_`, `CBS_` and the scroll bar's
# alignment pair have, which is a trap this file records four times.
# **SS_NOTIFY is the one worth counting**, because it is the whole of
# what makes a STATIC clickable: 17.6 wanted a TEST box that answers a
# double click, which is what the real Mouse applet's static 529 is.
#
SS = [(0x0100, "SS_NOTIFY"), (0x0080, "SS_NOPREFIX"),
      (0x1000, "SS_CENTERIMAGE"), (0x0800, "SS_SUNKEN")]

SBS = [(0x0001, "SBS_VERT"), (0x0002, "aligned near (TOP/LEFT)"),
       (0x0004, "aligned far (BOTTOM/RIGHT)"), (0x0008, "SBS_SIZEBOX"),
       (0x00010000, "WS_TABSTOP")]

CBS = [(0x0001, "CBS_SIMPLE"), (0x0002, "CBS_DROPDOWN"),
       (0x0003, "CBS_DROPDOWNLIST"), (0x0010, "CBS_OWNERDRAWFIXED"),
       (0x0020, "CBS_OWNERDRAWVARIABLE"), (0x0040, "CBS_AUTOHSCROLL"),
       (0x0080, "CBS_OEMCONVERT"), (0x0100, "CBS_SORT"),
       (0x0200, "CBS_HASSTRINGS"), (0x0400, "CBS_NOINTEGRALHEIGHT"),
       (0x0800, "CBS_DISABLENOSCROLL"),
       (0x00200000, "WS_VSCROLL"), (0x00010000, "WS_TABSTOP")]


def named(b, o):
    """A resource-style name, and where it ends: 0xFF+word, or a string."""
    if b[o] == 0xFF:
        return "#%d" % u16(b, o + 1), o + 3
    s, e = zstr(b, o)
    return s, e


def header_of(t):
    """
    The dialog's own x, y, cx, cy, menu, class and caption.

    The MENU and the CLASS are REPORTED rather than skipped, which is
    not thoroughness: 16.12 lost a milestone to the class field being
    read and thrown away - CALC's says "SciCalc", so its main window
    is its own class running its own window procedure - and 16.30 lost
    another to the menu field beside it. Both are printed because both
    have already cost something by being invisible.
    """
    style = u32(t, 0)
    menu, o = named(t, 13)
    cls, o = named(t, o)
    cap, o = zstr(t, o)
    return {
        "style": style,
        "n": t[4],
        "x": u16(t, 5), "y": u16(t, 7),
        "cx": u16(t, 9), "cy": u16(t, 11),
        "menu": menu, "cls": cls, "caption": cap,
        "after": o,
    }


def controls_in(t):
    """
    Walk a DIALOG template and yield every control WHOLE.

    One walk rather than two: `classes_in` is a wrapper over this, so
    the aggregate that sizes a milestone and the dump that reproduces a
    layout cannot disagree about where a field is. 16.26's rule - a
    comment asserting two things cannot drift is not a check that they
    have not.
    """
    h = header_of(t)
    o = h["after"]
    if h["style"] & 0x40:                   # DS_SETFONT
        o += 2
        _, o = zstr(t, o)
    for _ in range(h["n"]):
        if o + 14 > len(t):
            return
        rec = {"x": u16(t, o), "y": u16(t, o + 2),
               "cx": u16(t, o + 4), "cy": u16(t, o + 6),
               "id": u16(t, o + 8), "style": u32(t, o + 10)}
        o += 14                             # x y cx cy id style
        c = t[o]
        if c & 0x80:
            rec["cls"] = PRE.get(c, "?%02x" % c)
            o += 1
        else:
            rec["cls"], o = zstr(t, o)
        # The text is a NUL string, or 0xFF and a word naming a resource.
        if o < len(t) and t[o] == 0xFF:
            rec["text"] = "#%d" % u16(t, o + 1)
            o += 3
        else:
            rec["text"], o = zstr(t, o)
        yield rec
        if o >= len(t):
            return
        o += 1 + t[o]                       # creation data


def classes_in(t):
    """Each control's class, which is what the aggregate counts."""
    for rec in controls_in(t):
        STYLES.append((rec["cls"], rec["style"]))
        yield rec["cls"]


def dump(paths):
    """
    One file's dialogs, control by control, in DIALOG UNITS.

    The aggregate above sizes a milestone - three classes are 96 per
    cent of every control in the shipped desktop - and this is what
    REPRODUCES one, which is milestone 17's question. CALC's keypad is
    a template and nothing else in this project can read where its
    buttons are.

    The units are the template's own and are NOT pixels: 16.16 settled
    that this project's dialog base units are 5 by 13 where 3.11's font
    gave 8 by 16, so a layout copied as numbers comes out smaller here.
    What transfers is the STRUCTURE - which control, which id, which
    row - and that is what this prints.
    """
    for path in paths:
        try:
            tmpl = list(dialogs(path))
        except Exception as e:
            print("%s: %s" % (path, e))
            continue
        if not tmpl:
            continue
        print("%s" % os.path.basename(path))
        for t in tmpl:
            h = header_of(t)
            print('  DIALOG "%s"  at %d,%d  %dx%d du  style 0x%08x  '
                  '%d controls' % (h["caption"], h["x"], h["y"],
                                   h["cx"], h["cy"], h["style"], h["n"]))
            if h["cls"]:
                print('    CLASS "%s"%s' % (h["cls"], "   <- its own window"))
            if h["menu"]:
                print('    MENU %s' % h["menu"])
            for r in controls_in(t):
                print('    %-9s id %-5d %3d,%-3d %3dx%-3d  0x%08x  "%s"'
                      % (r["cls"], r["id"], r["x"], r["y"],
                         r["cx"], r["cy"], r["style"], r["text"]))


def survey(paths):
    """The aggregate: which control classes a set of binaries uses."""
    tally = collections.Counter()
    per = collections.defaultdict(set)

    for path in paths:
        name = path.split("/")[-1]
        try:
            for t in dialogs(path):
                for c in classes_in(t):
                    tally[c] += 1
                    per[c].add(name)
        except Exception as e:
            print("%-14s %s" % (name, e))

    print("  USES  FILES  CLASS")
    for c, n in tally.most_common():
        print("  %4d  %5d  %s" % (n, len(per[c]), c))

    for want, bits in (("LISTBOX", LBS), ("COMBOBOX", CBS), ("EDIT", ES),
                       ("SCROLLBAR", SBS), ("STATIC", SS)):
        seen = [s for c, s in STYLES if c == want]
        if not seen:
            continue
        print("\n  of %d %s controls:" % (len(seen), want))
        for m, name in bits:
            if want == "COMBOBOX" and m <= 3:
                n = sum(1 for s in seen if (s & 3) == m)
            else:
                n = sum(1 for s in seen if s & m)
            if n:
                print("    %4d  %s" % (n, name))


def main():
    if len(sys.argv) > 1 and sys.argv[1] == "--dump":
        dump(sys.argv[2:])
        return 0
    survey(sys.argv[1:])
    return 0


#
# **THE SURVEY WAS AT MODULE LEVEL AND THEREFORE RAN ON IMPORT**, which
# 17.6 found by trying to reuse `controls_in` from a throwaway: the
# import printed a whole aggregate report and the throwaway's own
# numbers never appeared. 17.3 added the functions above precisely so
# that they could be called, and left no way to call them.
#
# That matters beyond the inconvenience. CLAUDE.md's rule for
# `lmscan.py` is that it calls `neimports.wanted_by` "so that they
# cannot drift apart", and a module whose import has side effects is one
# nobody can follow that rule with - 16.26's `missing_of`, which drifted
# because the three callers each kept a copy.
#
if __name__ == "__main__":
    sys.exit(main())
