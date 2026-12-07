#!/usr/bin/env python3
"""
menuscan.py - what a MENU resource is made of, and what its letters say.

The measurement `dlgscan.py` is for dialogs, asked of the other resource
a shell reads. It exists because the keyboard route to a menu cannot be
sized any other way: an accelerator letter is not an entry point, so
`neimports.py` cannot see it, and it is not a control, so `dlgscan.py`
cannot either. What decides how the letter route has to WORK is in the
menu resources themselves, and this reads them.

The three questions it answers, each of which changes the design rather
than decorating it:

**HOW MANY ITEMS CARRY AN AMPERSAND**, because that decides whether the
letter is the primary route or an extra on top of the arrow keys. An
underline is drawn for each one already - `menu.c` has stripped and
underlined since 9.2 - so every one of them is a promise on the screen.

**WHETHER THE LETTERS ARE UNIQUE INSIDE ONE MENU.** Windows cycles the
selection among the matches and acts only when there is exactly one, and
that is two behaviours rather than one. A distribution whose letters are
all unique per menu can be served by the simpler half; one with
duplicates cannot, and the difference is not a judgement call.

**AND HOW DEEP THE TREES GO**, which is the submenu question: a popup
inside a popup is a second level of tracking and `menu.c` has one. The
count says whether that is a gap anything actually reaches.

A menu resource is a version word, a header-size word, and then items
depth first - the walk `neres.c` does, kept here rather than shelled out
to nedump for the reason icoscan.py gives: what this measures is the
CONTENT and nedump prints the table.

    python3 tools/menuscan.py [DIR] [--names a.exe b.exe ...]
    python3 tools/menuscan.py --dump a.exe      # one file, item by item
"""
import collections
import os
import struct
import sys

RT_MENU = 4

MF_POPUP = 0x0010
MF_END = 0x0080
MF_SEPARATOR = 0x0800

# What an item SHIPS as, which is a different question from what it is.
#
# Asked first in 16.45 of PROGMAN.EXE and again in 16.46 of WINFILE.EXE,
# both times with a throwaway - and both times the answer decided
# something: neither half of the shell ships a GREYED item, because both
# grey in WM_INITMENU, and WINFILE ships exactly one CHECKED item, which
# is what says a fresh File Manager opens in All File Details rather than
# that being somebody's choice. Two instances is where a probe stops
# being a probe.
MF_GRAYED = 0x0001
MF_DISABLED = 0x0002
MF_CHECKED = 0x0008


def ne_resources(blob):
    """Every resource in an NE, as (type, id, offset, length).

    Numbered types and ids only; a named one answers None, which is all
    this needs - a menu is RT_MENU or it is somebody's private type.
    """
    if len(blob) < 0x40 or blob[:2] != b'MZ':
        return []
    ne = struct.unpack_from('<H', blob, 0x3C)[0]
    if ne + 0x40 > len(blob) or blob[ne:ne + 2] != b'NE':
        return []

    rt = ne + struct.unpack_from('<H', blob, ne + 0x24)[0]
    rn = ne + struct.unpack_from('<H', blob, ne + 0x26)[0]
    if rt >= rn or rt + 2 > len(blob):
        return []

    shift = struct.unpack_from('<H', blob, rt)[0]
    at = rt + 2
    out = []
    while at + 8 <= len(blob):
        tid, count = struct.unpack_from('<HH', blob, at)
        if tid == 0:
            break
        at += 8
        for _ in range(count):
            if at + 12 > len(blob):
                return out
            off, ln, _flags, rid = struct.unpack_from('<HHHH', blob, at)
            at += 12
            out.append((tid & 0x7FFF if tid & 0x8000 else None,
                        rid & 0x7FFF if rid & 0x8000 else None,
                        off << shift, ln << shift))
    return out


def menu_items(blob, base, p, limit, depth, out, owner=0):
    """One level of a menu, appending (depth, owner, flags, id, text).

    Returns where it stopped. MF_END marks the last item AT ITS OWN
    LEVEL, so a nested popup's last item and the bar's last item both
    carry it - which is why this recurses rather than scanning.

    `owner` names the popup an item is IN, and it is not the same thing
    as the depth: every drop-down of a menu bar is at depth 1, so a
    letter count grouped by depth lumps File's items in with Edit's and
    reports collisions that no keystroke could ever see. A letter has to
    be unique inside ONE DROP-DOWN and nowhere wider.
    """
    if depth > 8:
        return limit
    while True:
        if p + 2 > limit:
            return p
        here = p
        flags = struct.unpack_from('<H', blob, base + p)[0]
        p += 2
        rid = 0
        if not (flags & MF_POPUP):
            if p + 2 > limit:
                return p
            rid = struct.unpack_from('<H', blob, base + p)[0]
            p += 2
        text = bytearray()
        while p < limit:
            c = blob[base + p]
            p += 1
            if c == 0:
                break
            text.append(c)
        out.append((depth, owner, flags, rid, text.decode('latin-1')))
        if flags & MF_POPUP:
            p = menu_items(blob, base, p, limit, depth + 1, out, here)
        if flags & MF_END:
            return p


def mnemonic(text):
    """The letter an ampersand marks, upper case, or None.

    A doubled ampersand is a literal one and marks nothing, which is the
    same rule `menu.c`'s stripper follows.
    """
    i = 0
    while i < len(text):
        if text[i] == '&':
            if i + 1 < len(text) and text[i + 1] == '&':
                i += 2
                continue
            if i + 1 < len(text):
                return text[i + 1].upper()
            return None
        i += 1
    return None


def dump(paths):
    """
    One file's menus, item by item, with the text.

    The aggregate `scan` prints is what sizes a milestone; this is what
    you need to REPRODUCE a menu, which is milestone 17's question
    rather than 16's - an application written here has to carry the same
    items in the same order with the same letters, and that is a fact in
    the resource rather than something to remember.

    Promoted out of a throwaway on 16.37's rule, before rather than
    after the second asking: milestone 17.1 names five applications and
    every one of them has a menu.
    """
    for path in paths:
        try:
            blob = open(path, 'rb').read()
        except OSError:
            continue
        res = [r for r in ne_resources(blob) if r[0] == RT_MENU]
        if not res:
            continue
        print('%s' % os.path.basename(path))
        for _t, rid, off, ln in res:
            if off + ln > len(blob) or ln < 4:
                continue
            got = []
            menu_items(blob, off, 4, ln, 0, got)
            if not got:
                continue
            print('  MENU %s, %d items' % (rid, len(got)))
            for depth, _owner, flags, iid, text in got:
                marks = []
                if flags & MF_POPUP:
                    marks.append('popup')
                if flags & MF_CHECKED:
                    marks.append('CHECKED')
                if flags & (MF_GRAYED | MF_DISABLED):
                    marks.append('greyed')
                if (flags & MF_SEPARATOR) or not text:
                    print('    %s%-28s' % ('  ' * depth, '---- separator'))
                    continue
                note = (' [%s]' % ' '.join(marks)) if marks else ''
                print('    %s%-28s id %-6s flags 0x%04x%s'
                      % ('  ' * depth, text, iid, flags, note))


def scan(paths):
    menus = 0
    files = 0
    items = 0
    popups = 0
    seps = 0
    withamp = 0
    plain = 0
    maxdepth = 0
    deep = 0                        # menus with a popup inside a popup
    dupmenus = 0                    # levels where one letter is shared
    dupexample = []
    letters = collections.Counter()
    checked = []                    # what each resource SHIPS ticked
    greyed = []                     # and what it ships unavailable

    for path in paths:
        try:
            blob = open(path, 'rb').read()
        except OSError:
            continue
        res = [r for r in ne_resources(blob) if r[0] == RT_MENU]
        if not res:
            continue
        files += 1
        for _t, rid, off, ln in res:
            if off + ln > len(blob) or ln < 4:
                continue
            got = []
            menu_items(blob, off, 4, ln, 0, got)
            if not got:
                continue
            menus += 1
            bypopup = collections.defaultdict(list)
            for depth, owner, flags, _id, text in got:
                items += 1
                maxdepth = max(maxdepth, depth)
                if depth >= 2:
                    deep += 1
                if flags & MF_CHECKED:
                    checked.append('%s menu %s: %s'
                                   % (os.path.basename(path), rid, text))
                if flags & (MF_GRAYED | MF_DISABLED):
                    greyed.append('%s menu %s: %s'
                                  % (os.path.basename(path), rid, text))
                if flags & MF_POPUP:
                    popups += 1
                elif (flags & MF_SEPARATOR) or not text:
                    seps += 1
                    continue
                m = mnemonic(text)
                if m:
                    withamp += 1
                    letters[m] += 1
                    bypopup[owner].append(m)
                else:
                    plain += 1
            for owner, ms in bypopup.items():
                c = collections.Counter(ms)
                dup = [k for k, v in c.items() if v > 1]
                if dup:
                    dupmenus += 1
                    if len(dupexample) < 8:
                        dupexample.append('%s menu %s popup at %d: %s' % (
                            os.path.basename(path), rid, owner,
                            ','.join(sorted(dup))))

    print('%d files carry a MENU resource, %d menus, %d items'
          % (files, menus, items))
    print('  %4d popups' % popups)
    print('  %4d separators' % seps)
    print('  %4d items with an ampersand' % withamp)
    print('  %4d items with none - reachable only by the arrow keys' % plain)
    print('  deepest nesting %d; %d items sit two levels down or more'
          % (maxdepth, deep))
    print('  %4d items ship MF_CHECKED - the DEFAULT, baked in'
          % len(checked))
    for e in checked[:8]:
        print('    %s' % e)
    print('  %4d items ship greyed - an application greys in '
          'WM_INITMENU instead' % len(greyed))
    for e in greyed[:8]:
        print('    %s' % e)
    print('  %d DROP-DOWNS share a letter between two of their own items' % dupmenus)
    for e in dupexample:
        print('    %s' % e)
    print('  the ten commonest letters: %s'
          % ' '.join('%s%d' % (k, v) for k, v in letters.most_common(10)))


def main(argv):
    if '--dump' in argv:
        i = argv.index('--dump')
        dump([p for p in argv[i + 1:] if os.path.isfile(p)])
        return 0
    if '--names' in argv:
        i = argv.index('--names')
        paths = argv[i + 1:]
    else:
        d = argv[0] if argv else '/tmp/w311exp'
        paths = [os.path.join(d, f) for f in sorted(os.listdir(d))]
    scan([p for p in paths if os.path.isfile(p)])
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
