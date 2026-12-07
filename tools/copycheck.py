#!/usr/bin/env python3
"""
copycheck.py - which text in this project's source appears in somebody
else's binaries, word for word.

    python3 tools/copycheck.py [--words N] [--all] REFDIR [REFDIR ...]

The rule it checks is the one "Visual fidelity" and decision 9 set for
words: a menu label, a button caption or a field name is part of how a
program is operated and stays as 3.1 had it, but a SENTENCE - an error
message, a status line, a prompt that explains something - is writing,
and the words here are this project's own. So this takes every string
literal in src/ with at least N words (default 5), and every sentence of
the help text, and looks for it in every file under the REFDIRs - the
media's own binaries, which are never in this repository.

Two passes, and both are reported:

  exact       the bytes, unescaped, are in a reference file as they are
  normalised  the same words in the same order once case, punctuation,
              ampersands and printf conversions are taken out, and with
              Mullion read as Windows - which is what finds a copy that
              changed a full stop, a %d or only the system's name

A hit is a string to reword, not proof of anything; a three-word phrase
can occur in two programs by coincidence, which is why the threshold is
words rather than characters. --all prints the strings that passed as
well, which is what to read when the threshold is in question.

Nothing is read from the references but their bytes: no format is
parsed, so a string table, a dialog template and a data segment are all
searched the same way.
"""

import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SOURCES = [('src/win16', ('.rc', '.c', '.h')),
           ('src/kernel', ('.c', '.h')),
           ('src/help', ('.txt',)),
           ('include', ('.h',))]

ESC = {'n': '\n', 't': '\t', 'r': '\r', '0': '\0', '\\': '\\',
       '"': '"', "'": "'", 'a': '\a', 'b': '\b', 'f': '\f', 'v': '\v'}


def unescape(s):
    out, i = [], 0
    while i < len(s):
        c = s[i]
        if c != '\\' or i + 1 >= len(s):
            out.append(c)
            i += 1
            continue
        n = s[i + 1]
        if n in '01234567':
            m = re.match(r'[0-7]{1,3}', s[i + 1:])
            out.append(chr(int(m.group(0), 8) & 0xFF))
            i += 1 + len(m.group(0))
        elif n == 'x':
            m = re.match(r'[0-9a-fA-F]{1,2}', s[i + 2:])
            if m:
                out.append(chr(int(m.group(0), 16)))
                i += 2 + len(m.group(0))
            else:
                out.append('x')
                i += 2
        else:
            out.append(ESC.get(n, n))
            i += 2
    return ''.join(out)


def literals(text):
    """Every string literal, adjacent ones joined as the compiler joins
    them, with the line it starts on. Comments are skipped; so is a
    character constant, which may hold a quote."""
    out = []
    i, n, line = 0, len(text), 1
    cur, cur_line, last_end = None, 0, 0
    while i < n:
        c = text[i]
        if c == '\n':
            line += 1
            i += 1
            continue
        if text.startswith('/*', i):
            j = text.find('*/', i + 2)
            j = n if j < 0 else j + 2
            line += text.count('\n', i, j)
            i = j
            continue
        if text.startswith('//', i):
            j = text.find('\n', i)
            i = n if j < 0 else j
            continue
        if c == "'":
            m = re.match(r"'(\\.|[^'\\\n])*'", text[i:])
            i += len(m.group(0)) if m else 1
            continue
        if c == '"':
            m = re.match(r'"((?:\\.|""|[^"\\\n])*)"', text[i:])
            if not m:
                i += 1
                continue
            body = unescape(m.group(1).replace('""', '"'))
            between = text[last_end:i]
            if cur is not None and between.strip() == '':
                cur += body
            else:
                if cur is not None:
                    out.append((cur_line, cur))
                cur, cur_line = body, line
            i += len(m.group(0))
            last_end = i
            continue
        if not c.isspace() and cur is not None:
            out.append((cur_line, cur))
            cur = None
        i += 1
    if cur is not None:
        out.append((cur_line, cur))
    return out


def help_sentences(text):
    """The help source's running text, a sentence at a time. Comments,
    topic headers and keyword lines - mkhlp.py's markup - are not prose."""
    out = []
    para, start = [], 0
    for no, raw in enumerate(text.split('\n'), 1):
        s = raw.strip()
        if (not s or s.startswith(('//', '= ', '##')) or
                re.match(r'(title|keywords|browse|window):', s)):
            if para:
                out += [(start, x) for x in
                        re.split(r'(?<=[.?!])\s+', ' '.join(para))]
            para = []
            continue
        if not para:
            start = no
        para.append(re.sub(r'\{[^}]*\}', '', s))
    if para:
        out += [(start, x) for x in re.split(r'(?<=[.?!])\s+', ' '.join(para))]
    return out


def norm(s):
    # Milestone 22 put Mullion where the system named itself, so a copy
    # that changed only that word is still a copy.
    s = re.sub(r'(?i)mullion', 'windows', s.replace('&', ''))
    s = re.sub(r'%[-+ #0]*\d*(\.\d+)?[lh]?[a-zA-Z]', ' ', s)
    s = re.sub(r'[^A-Za-z0-9]+', ' ', s)
    return s.lower().strip()


def words(s):
    return len(norm(s).split())


def load_refs(dirs):
    raw, normed = [], []
    for d in dirs:
        for base, _, files in os.walk(d):
            for f in files:
                p = os.path.join(base, f)
                try:
                    b = open(p, 'rb').read()
                except OSError:
                    continue
                raw.append((p, b))
                runs = re.findall(rb'[\x20-\x7e\t\r\n]{8,}', b)
                normed.append((p, '\0'.join(norm(r.decode('latin-1'))
                                            for r in runs)))
    return raw, normed


def main():
    args = sys.argv[1:]
    minw, show_all = 5, False
    while args and args[0].startswith('--'):
        a = args.pop(0)
        if a == '--words':
            minw = int(args.pop(0))
        elif a == '--all':
            show_all = True
        else:
            sys.exit(__doc__)
    if not args:
        sys.exit(__doc__)
    raw, normed = load_refs(args)
    print('copycheck: %d reference files' % len(raw))

    total = hits = 0
    for sub, exts in SOURCES:
        for base, _, files in os.walk(os.path.join(ROOT, sub)):
            for f in sorted(files):
                if not f.endswith(exts) or f.endswith('_gen.c'):
                    continue
                path = os.path.join(base, f)
                text = open(path, encoding='latin-1').read()
                rel = os.path.relpath(path, ROOT).replace('\\', '/')
                cands = (help_sentences(text) if f.endswith('.txt')
                         else literals(text))
                for line, s in cands:
                    if words(s) < minw:
                        continue
                    total += 1
                    b = s.encode('latin-1', 'replace')
                    where = next((p for p, r in raw if b in r), None)
                    kind = 'exact'
                    if not where:
                        ns = norm(s)
                        where = next((p for p, r in normed if ns in r), None)
                        kind = 'normalised'
                    if where:
                        hits += 1
                        print('%s:%d: %s [%s, %s]' % (
                            rel, line, s.encode('unicode_escape').decode(),
                            kind, os.path.basename(where)))
                    elif show_all:
                        print('%s:%d: ok: %s' % (
                            rel, line, s.encode('unicode_escape').decode()))
    print('copycheck: %d of %d strings of %d or more words found in the '
          'references' % (hits, total, minw))
    sys.exit(1 if hits else 0)


if __name__ == '__main__':
    main()
