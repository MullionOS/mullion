#!/usr/bin/env python3
"""
seecheck.py - does every section this project names actually exist?

CLAUDE.md states the rule in so many words: "Anywhere this file says
'see' and then a title in quotation marks, that is `docs/milestones.md`
unless the title is one of the headings above." That is a promise about
two files, and a promise about two files is the shape this project has
recorded going stale six times under "a note is not a test".

Nothing checked it. A reference whose section was renamed, or never
written, reads exactly like one that resolves - and the only way to
find out was to look, which is why nobody did.

    python3 tools/seecheck.py

It prints every reference that does not resolve, and the total, and
exits non-zero when any is missing. The total is the CONTROL: a run
that finds nothing because the pattern matched nothing looks identical
to a clean one, which is the failure mode this project has paid for in
five separate milestones.

**The reference may be wrapped across lines**, which is why the text is
flattened before matching - the first version of this was line-based
and found two references where there are more than a hundred.
"""
import re
import sys

MD = "CLAUDE.md"
REC = "docs/milestones.md"


def headings(path, levels=("## ", "### ", "#### ")):
    out = set()
    for line in open(path, newline='').read().split("\n"):
        for lv in levels:
            if line.startswith(lv):
                out.add(line[len(lv):].strip())
                break
    return out


def main():
    text = open(MD, newline='').read()

    #
    # A reference may wrap, and inside a fenced block the continuation
    # line begins with the shell's own `#` - so flattening naively
    # produces `"What a # whole desktop wants"`, which is a reference
    # that resolves in the file and not in the check. Drop a leading
    # comment marker before collapsing.
    #
    text = re.sub(r"\n\s*#", "\n", text)
    flat = re.sub(r"\s+", " ", text)

    # `See "..."` and `see "..."`, which is how this file names a section.
    refs = re.findall(r'[Ss]ee "([^"]+)"', flat)

    known = headings(MD) | headings(REC)

    #
    # **A REFERENCE RESOLVES IF THE SECTION CAN BE FOUND, WHICH IS NOT
    # THE SAME AS THE NAMES BEING EQUAL.** Prose names a section by its
    # first clause - "Visual fidelity" for "Visual fidelity (settled)",
    # "Waiting" for "Waiting, paid for in milestone 12.18" - and that
    # is ordinary English rather than a stale pointer. So a prefix
    # counts, and the EXACT figure is reported beside it because the
    # stricter claim is the one the rule in CLAUDE.md actually makes.
    #
    def resolves(r):
        if r in known:
            return "exact"
        for h in known:
            if h.startswith(r) and h[len(r):len(r) + 1] in (",", " ", ":",
                                                           "(", "-"):
                return "prefix"
        return None

    exact = prefix = 0
    missing = []
    for r in refs:
        kind = resolves(r)
        if kind == "exact":
            exact += 1
        elif kind == "prefix":
            prefix += 1
        else:
            missing.append(r)

    for r in missing:
        print("  MISSING  %r" % r)

    print("%d references: %d exact, %d by first clause, %d MISSING; "
          "%d headings" % (len(refs), exact, prefix, len(missing),
                           len(known)))
    return 1 if missing else 0


if __name__ == "__main__":
    sys.exit(main())
