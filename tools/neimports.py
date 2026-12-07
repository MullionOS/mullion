#!/usr/bin/env python3
"""
neimports.py - what an NE module asks for, by name, and what we have.

This is the measuring instrument for the Win16 side, and it answers the
question nothing in this project had ever asked: what does a REAL
Windows program import?

Everything Win16 loaded here until now was built against entry points
this project chose - thirteen of them, in a module called WIN311 that
does not exist outside this repository. So "which parts of KERNEL, USER
and GDI are missing" has only ever been answered out of documentation.

    ./build/nedump                        parses the module
    tools/mkwin16names.py                 supplies name <- ordinal
    spec/*.spec                           says what we implement

The output is three numbers: what the module wants, what we have, and
the difference. The third one is the milestone.

With --survey and several binaries it answers a different question, and
a more useful one for planning: across a SET of applications, what is
the union, which entry points do the most of them want, and - the one
that actually orders the work - what does each application cost once
the ones before it have been done. One application says what one
application needs; twenty-four say what a desktop needs, and the
overlap between them is where the plan comes from.
"""

import collections
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)

IMPORT = re.compile(r'\b([A-Z][A-Z0-9_]{1,15})\.(@?[A-Za-z0-9_]+)\b')
MODULES = re.compile(r'^\s*\d+\s+([A-Z][A-Z0-9_]*)\s*$')


GEN_NAME = re.compile(r'^\s*\{\s*"([A-Z0-9_]+)"\s*,\s*(\d+)\s*,'
                      r'\s*"([A-Za-z0-9_@]+)"\s*\}')


def win16_names(libs):
    """name <- (module, ordinal).

    **OUT OF THE GENERATED TABLE FIRST, AND THAT IS THE POINT.**
    `src/kernel/win16names_gen.c` is what the KERNEL names an entry
    point with, so it is what the survey has to agree with - and this
    file used to rebuild its own copy from its own list of import
    libraries, which is two lists of the same thing. 16.26 found exactly
    that shape one level along, when `missing_of` had a second
    implementation inside the survey, and recorded the rule: a comment
    asserting that two things cannot drift is not a check that they
    have not.

    It matters here and not only in principle. The generated table can
    hold names an import library does not have - COMMCTRL and SCONFIG
    are read out of the modules' own export tables, because Open Watcom
    ships no library for either - so a host tool reading only the
    libraries reports as anonymous the very entry points the kernel can
    name.

    The libraries stay as the fallback, for a checkout whose generated
    file has been removed.
    """
    gen = os.path.join(ROOT, 'src', 'kernel', 'win16names_gen.c')
    table = {}
    if os.path.exists(gen):
        for line in open(gen):
            m = GEN_NAME.match(line)
            if m:
                table[(m.group(1), int(m.group(2)))] = m.group(3)
    if table:
        return table

    sys.path.insert(0, HERE)
    import mkwin16names

    for lib in libs:
        if not os.path.exists(lib):
            continue
        for module, ordinal, name in mkwin16names.imports(lib):
            table.setdefault((module, ordinal), name)
    return table


#
# **EVERY IMPORT LIBRARY, NOT ONLY windows.lib.** That one is KERNEL,
# USER, GDI, KEYBOARD, SOUND and WIN87EM - the system this project
# reimplements - and the twenty-four shipped applications import from
# thirteen other modules beside it. Until 16.17 this tool printed those as
# `COMMDLG.@1` and `SHELL.@9`, so the list that CHOOSES each milestone
# was a list of numbers at exactly the point where it stopped being a
# list of things this kernel already half knows about.
#
# Naming them changed what the list meant rather than only how it read.
# `SHELL.@9`, `@11` and `@12` are DragAcceptFiles, DragQueryFile and
# DragFinish - three of the five most-wanted missing entry points are
# drag and drop, and all three are a few lines each. As numbers they
# looked like a subsystem.
#
# Same lesson as 16.9's `__WINFLAGS`, which is in CLAUDE.md: this is the
# file that sizes milestones, and a measurement that cannot name a thing
# plans around a guess about it.
#
LIBS = ('windows commdlg shell toolhelp ver mmsystem ddeml '
        'olecli olesvr lzexpand').split()


def lib_paths():
    root = os.path.join(os.environ.get('WATCOM', '/opt/watcom'),
                        'lib286', 'win')
    return [os.path.join(root, n + '.lib') for n in LIBS]


def implemented(names=None):
    """(module, ordinal) and (module, NAME) this kernel actually has.

    Both forms, because both are real: an IMPORTORDINAL fixup names a
    number and an IMPORTNAME fixup names a string, and the loader
    resolves whichever it is given. What is NOT true is that one implies
    the other, which is the mistake 16.14 paid for - see the note in the
    caller, and the cross-check below.
    """
    have = set()
    specdir = os.path.join(ROOT, 'spec')

    if not os.path.isdir(specdir):
        return have

    for fn in sorted(os.listdir(specdir)):
        if not fn.endswith('.spec'):
            continue

        module = fn[:-5].upper()
        for line in open(os.path.join(specdir, fn)):
            line = line.split('#', 1)[0].strip()
            if not line:
                continue
            parts = line.split()
            if len(parts) < 2 or not parts[0].isdigit():
                continue
            ordinal, name = int(parts[0]), parts[1].upper()
            have.add((module, ordinal))
            have.add((module, name))

            #
            # **AND THE TWO HAVE TO AGREE WITH THE PUBLISHED TABLE.**
            # gdi.spec has carried the warning since 16.1: an ordinal
            # invented for our convenience sends a 1993 binary to a
            # function of the same shape and the wrong meaning. 16.14 found
            # one, and what made it survive was that this tool and
            # apitest's own link script had both been written from the
            # same wrong number. `win16_check_ordinals` does this at boot;
            # this is the same comparison where a milestone gets sized.
            #
            if names:
                real = names.get((module, ordinal))
                if real and real.upper() != name:
                    sys.stderr.write(
                        'neimports: %s.%d is %s and %s calls it %s\n'
                        % (module, ordinal, real, fn, name))

    have |= exported_data()
    return have


DATA_EXPORT = re.compile(
    r'win16_export_data\s*\(\s*"([A-Z]+)"\s*,\s*(\d+)\s*,\s*"([^"]+)"')


def exported_data():
    """
    Entry points that are DATA rather than functions.

    **NOT EVERY EXPORT IS A SPEC LINE.** A few are variables - KERNEL's
    __WINFLAGS is a DWORD a program imports the ADDRESS of, not a call -
    and those are registered at runtime with `win16_export_data` rather
    than generated from spec/. Reading only the spec files made this tool
    report WINVER.EXE as one entry point short of running when it was
    not: it ran on the first attempt, and the boot log said so.

    That is worth more than the one name. This file is what SIZES a
    milestone, and a measurement that under-reports is one that plans
    work already done.
    """
    found = set()
    kdir = os.path.join(ROOT, 'src', 'kernel')

    if not os.path.isdir(kdir):
        return found

    for fn in sorted(os.listdir(kdir)):
        if not fn.endswith('.c'):
            continue
        try:
            text = open(os.path.join(kdir, fn), errors='replace').read()
        except OSError:
            continue
        for module, ordinal, name in DATA_EXPORT.findall(text):
            found.add((module, int(ordinal)))
            found.add((module, name.upper()))

    return found


def native():
    """Entry points that already exist in this kernel as native C.

    By NAME and by regular expression, so this says a function of that
    name is DEFINED here - not that it has the Win16 signature a thunk
    needs. That second question is settled by the spec file's
    argument-byte count, and this is deliberately the weaker claim.
    """
    have = set()
    src = os.path.join(ROOT, 'src/kernel')

    if not os.path.isdir(src):
        return have

    pat = re.compile(r'^[A-Za-z_][A-Za-z0-9_ \*]*?\b'
                     r'([A-Za-z_][A-Za-z0-9_]*)[ \t]*\(', re.M)

    for fn in sorted(os.listdir(src)):
        if not fn.endswith('.c'):
            continue
        text = open(os.path.join(src, fn), encoding='utf-8',
                    errors='replace').read()
        for m in pat.finditer(text):
            have.add(m.group(1).upper())

    return have


COMPANION = {}
COMPANION_OK = {}


def dump_of(path):
    """nedump's output WITHOUT its first line.

    That line is the file's own name and size, and `IMPORT` matches
    MODULE.ENTRY anywhere in the text - so `RECORDER.EXE (39152 bytes)`
    reads as an import of EXE from a module called RECORDER.

    It was invisible for as long as no binary had its own base name in
    its module reference table, because the `module not in refs` filter
    threw it away. A companion library is exactly the case where it
    does, which is why 16.24 is where this surfaced.
    """
    out = subprocess.run([os.path.join(ROOT, 'build/nedump'), path],
                         capture_output=True, text=True).stdout
    return out.split('\n', 1)[1] if '\n' in out else out


def companion_path(path, module):
    """`NAME.DLL` beside this binary, or None.

    Where the loader looks first, and for the same reason: a companion
    library is one half of its application rather than a system
    component - see nedll.c.
    """
    here = os.path.dirname(os.path.abspath(path))
    for cand in (module.upper() + '.DLL', module.lower() + '.dll'):
        dll = os.path.join(here, cand)
        if os.path.exists(dll):
            return dll
    return None


def companion_exports(dll):
    """The ordinals and names a library exports, from its name tables."""
    if dll in COMPANION:
        return COMPANION[dll]

    found = set()
    dump = dump_of(dll)
    for m in re.finditer(r'^\s*@(\d+)\s+(\S+)', dump, re.M):
        found.add(int(m.group(1)))
        found.add(m.group(2).upper())

    COMPANION[dll] = found
    return found


def companion_ok(path, module, names, have, depth=0):
    """Whether a companion library would actually satisfy an import.

    **THE INSTRUMENT WAS WRONG IN BOTH DIRECTIONS IN ONE MILESTONE**,
    which is what makes this worth the recursion. It first called
    thirteen of RECORDER.EXE's entry points missing while the kernel ran
    them - because they come from RECORDER.DLL, which ships beside it -
    and then, once taught to look, credited EVERY library sitting in the
    same directory, so MPLAYER read as three entry points short on the
    strength of an MMSYSTEM.DLL whose own imports nothing here answers.

    **The kernel refuses a library that is short**, because a segment
    with an unwritten fixup in it is a far call to nothing - see the
    tally in nedll.c. So this asks the same question of the same file,
    recursively and with a cap, and credits the exports only when the
    answer is the one the loader would act on.
    """
    dll = companion_path(path, module)
    if not dll:
        return None
    key = (dll, depth)
    if key in COMPANION_OK:
        return COMPANION_OK[key]

    COMPANION_OK[key] = None        # a cycle is not satisfied
    ok = None
    if depth < 4 and not missing_of(dll, names, have, depth + 1):
        ok = companion_exports(dll)
    COMPANION_OK[key] = ok
    return ok


def missing_of(path, names, have, depth=0):
    """Every (module, LABEL) this binary imports and cannot get.

    One function for the per-binary report, the survey and the companion
    recursion, so that the three cannot drift apart - which is the same
    reason this file answers the single-binary and the set question
    rather than there being two of it.
    """
    dump = dump_of(path)
    refs = module_refs(dump)

    out = set()
    for m in IMPORT.finditer(dump):
        module, entry = m.group(1), m.group(2)
        if module not in refs:
            continue
        if entry.startswith('@'):
            ordinal = int(entry[1:])
            label = names.get((module, ordinal), entry)
            got = (module, ordinal) in have
        else:
            ordinal, label = 0, entry.upper()
            got = (module, label) in have

        if not got:
            exports = companion_ok(path, module, names, have, depth)
            if exports and (ordinal in exports or label.upper() in exports):
                got = True

        if not got:
            out.add((module, label))

    return out


def wanted_by(path, names):
    """What one binary imports: {(module, NAME): ordinal or 0}.

    The ordinal is kept beside the name rather than thrown away, because
    the two are different questions and only one of them is the one the
    loader will ask. A zero means the import named a string.
    """
    dump = dump_of(path)
    refs = module_refs(dump)

    out = {}
    for m in IMPORT.finditer(dump):
        module, entry = m.group(1), m.group(2)
        if module not in refs:
            continue
        if entry.startswith('@'):
            ordinal = int(entry[1:])
            label = names.get((module, ordinal), entry)
        else:
            ordinal, label = 0, entry.upper()

        out[(module, label)] = ordinal

    return out


def survey(paths, names):
    nat = native()

    per = {}
    where = {}
    for path in paths:
        per[os.path.basename(path)] = wanted_by(path, names)
        where[os.path.basename(path)] = path

    n = len(per)
    union = set()
    for w in per.values():
        union |= set(w)

    users = collections.Counter()
    for w in per.values():
        for key in w:
            users[key] += 1

    print('=== the union across %d binaries ===' % n)
    bymod = collections.Counter(k[0] for k in union)
    for module, count in bymod.most_common():
        print('  %-10s %3d' % (module, count))
    print('  %-10s %3d distinct entry points' % ('TOTAL', len(union)))
    print('  %-10s %3d of them already exist here as native C'
          % ('have', len({k for k in union if k[1] in nat})))

    print()
    print('=== cheapest first, and what each one adds ===')
    print('  %-12s %6s %6s %8s  %s'
          % ('BINARY', 'WANTS', 'NEW', 'RUNNING', 'new that are native'))

    done = set()
    for app in sorted(per, key=lambda a: len(per[a])):
        new = set(per[app]) - done
        done |= set(per[app])
        print('  %-12s %6d %6d %8d  %d'
              % (app, len(per[app]), len(new), len(done),
                 len({k for k in new if k[1] in nat})))

    print()
    print('=== wanted by the most of them ===')
    print('  %-4s %-9s %-24s %s' % ('OF %d' % n, 'MODULE', 'ENTRY', 'have?'))
    for (module, name), count in users.most_common(40):
        print('  %-4d %-9s %-24s %s'
              % (count, module, name, 'native' if name in nat else ''))

    print()
    print('=== the tail ===')
    spread = collections.Counter(users.values())
    for k in sorted(spread):
        print('  wanted by %2d of %d: %3d entry points' % (k, n, spread[k]))

    #
    # **WHAT IS STILL MISSING, RANKED BY HOW MANY OF THEM WANT IT.**
    #
    # This is the question 16.13 had to write a throwaway script to ask,
    # and the answer was that the whole Win16 file API had been
    # implemented since 11.6 and exposed only under a module this project
    # invented for itself. The instrument existed; the query did not.
    # It lives here now, so that "what should the next milestone be" is
    # a command rather than an afternoon.
    #
    # It is a different question from the one above it. "Wanted by the
    # most" is dominated by the startup path every application shares
    # and which has been answered since 16.2; what plans work is what is
    # wanted and NOT ANSWERED.
    #
    #
    # **AND IT ASKS THROUGH `missing_of`, WHICH IS THE POINT OF THAT
    # FUNCTION.** It said in its own docstring that it was "one function
    # for the per-binary report, the survey and the companion recursion,
    # so that the three cannot drift apart" - and the survey had its own
    # copy of the test, written before 16.24 taught the other one about a
    # companion library. So `neimports.py RECORDER.EXE` said nothing was
    # missing and `--survey` said thirteen were, out of one file, on the
    # same afternoon. **A comment asserting that two things cannot drift
    # is not a check that they have not.**
    #
    have = implemented(names)
    short = collections.Counter()
    blocked = collections.Counter()

    for app, w in per.items():
        gone = missing_of(where[app], names, have)
        for key in gone:
            short[key] += 1
        blocked[app] = len(gone)

    print()
    print('=== still missing, by how many of the %d want it ===' % n)
    if not short:
        print('  nothing: every entry point the set imports is answered')
    for (module, label), count in short.most_common(40):
        print('  %-4d %-9s %-24s %s'
              % (count, module, label, 'native' if label in nat else ''))

    #
    # **AND THE SAME THING GROUPED, WHICH IS THE RANKING TO TRUST.**
    #
    # 16.22 had to ask this by hand and recorded why: counting ENTRY
    # POINTS measures the width of an interface and counting SUBSYSTEMS
    # measures the depth, and the two disagree in both directions. The
    # registry led the list above at seven while regions - spelled
    # across ten names rather than five - was level on applications and
    # larger in work. 16.17 met the error the other way round, when drag
    # and drop read as three unnamed ordinals and looked like a project.
    #
    # A module is not a subsystem, but for the thirteen libraries
    # outside KERNEL, USER and GDI it is close enough to rank by, and
    # for the three that ARE this project the split by application says
    # whether a name is one everybody wants or one somebody wants.
    #
    print()
    print('=== still missing, grouped by module ===')
    print('  %-9s %6s %6s  %s' % ('MODULE', 'ENTRY', 'APPS', 'most wanted'))
    by_mod = collections.defaultdict(list)
    for (module, label), count in short.items():
        by_mod[module].append((count, label))
    rows = []
    for module, items in by_mod.items():
        items.sort(reverse=True)
        apps = len({a for a, g in blocked.items() if g and any(
            m == module for (m, _l), o in per[a].items()
            if not (((m, o) in have) if o else ((m, _l) in have)))})
        rows.append((len(items), apps, module, items[0]))
    for nent, apps, module, top in sorted(rows, reverse=True):
        print('  %-9s %6d %6d  %s (%d)' % (module, nent, apps, top[1], top[0]))

    print()
    print('=== how far each one is from running ===')
    for app, gap in sorted(blocked.items(), key=lambda kv: (kv[1], kv[0])):
        print('  %-12s %3d of %3d missing' % (app, gap, len(per[app])))

    return 0


def module_refs(dump):
    """The module reference table, which is the honest list of what a
    binary depends on even before any relocation is read."""
    out, inside = [], False
    for line in dump.splitlines():
        if line.startswith('Module reference table'):
            inside = True
            continue
        if inside:
            m = MODULES.match(line)
            if m:
                out.append(m.group(1))
            elif line.strip() and not line[0].isspace():
                break
    return out


def main():
    args = sys.argv[1:]
    as_survey = '--survey' in args
    if as_survey:
        args.remove('--survey')

    if not args:
        print(__doc__)
        print('usage: neimports.py [--survey] <module.exe> [more.exe ...]')
        return 1

    names = win16_names(lib_paths())
    if as_survey:
        return survey(args, names)

    have = implemented(names)

    grand = collections.defaultdict(set)

    for path in args:
        dump = dump_of(path)

        refs = module_refs(dump)
        wanted = collections.defaultdict(set)

        for m in IMPORT.finditer(dump):
            module, entry = m.group(1), m.group(2)
            if module not in refs:
                continue
            wanted[module].add(entry)
            grand[module].add(entry)

        total = sum(len(v) for v in wanted.values())
        print('%s' % os.path.basename(path))
        print('  depends on: %s' % (', '.join(refs) or '(nothing)'))

        for module in sorted(wanted, key=lambda k: -len(wanted[k])):
            missing = []
            for entry in sorted(wanted[module]):
                if entry.startswith('@'):
                    ordinal = int(entry[1:])
                    key = (module, ordinal)
                    label = names.get(key, entry)
                    #
                    # **AN IMPORT BY ORDINAL IS SATISFIED BY AN ORDINAL.**
                    # This used to accept a match on the NAME as well,
                    # which is how a spec line with the right name and the
                    # wrong number read as implemented on the host and was
                    # missing in the kernel - see 16.14, where LOADMENU sat
                    # at USER.215 (which is FLUSHCOMM) and this tool
                    # reported WINMINE as eight entry points short when it
                    # was nine. A relocation names an ordinal and the
                    # loader resolves an ordinal; the name beside it here
                    # is a comment as far as that is concerned.
                    #
                    got = key in have
                else:
                    label = entry.upper()
                    got = (module, label) in have

                #
                # **OR A COMPANION LIBRARY SUPPLIES IT**, which the
                # kernel's loader resolves at load time from the DLL
                # beside the file - and only when that library is
                # itself complete, because the loader refuses a short
                # one. See companion_ok, which says what this cost to
                # get right in both directions.
                #
                if not got:
                    exports = companion_ok(path, module, names, have)
                    if exports and ((entry.startswith('@')
                                     and int(entry[1:]) in exports)
                                    or label.upper() in exports):
                        got = True

                if not got:
                    missing.append(label)

            print('    %-9s %2d wanted, %2d missing' %
                  (module, len(wanted[module]), len(missing)))
            if missing:
                line = '      '
                for name in missing:
                    if len(line) + len(name) > 72:
                        print(line)
                        line = '      '
                    line += name + ' '
                if line.strip():
                    print(line)

        print('  %d distinct entry points' % total)
        print()

    if len(args) > 1:
        total = sum(len(v) for v in grand.values())
        print('across all of them: %d distinct entry points' % total)
        for module in sorted(grand, key=lambda k: -len(grand[k])):
            print('  %-9s %d' % (module, len(grand[module])))

    return 0


if __name__ == '__main__':
    sys.exit(main())
