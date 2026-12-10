#!/usr/bin/env python3
"""
mkstubs.py - a logging stub for every Win16 entry point this kernel lacks.

A Win16 module that imports one entry point the kernel does not answer is
not run at all, because a segment with an unwritten fixup in it is a far
call to nothing - and a library one import short is not loaded, so the
program that wanted it says "insufficient memory" or nothing. An installer
imports hundreds of things and calls a handful of them. So for the
installers milestone the gap is closed in bulk: every entry point the
vendor's import libraries name, in a module this kernel already IS, gets a
stub that answers zero and says so in the log the first time it is called.
That turns "will not load" into a line naming what to write next.

THE ARGUMENT BYTES ARE THE WHOLE DIFFICULTY, and they come from the
vendor's own SDK headers rather than from memory: a PASCAL callee cleans
its caller's stack, so a stub's `retf N` must be exact or the caller's
stack is wrong somewhere else entirely. Each prototype is parsed and every
argument's type resolved through the headers' typedefs to a size on the
16-bit stack. A type that cannot be resolved with certainty - a bare `*`
whose size depends on the memory model, a struct passed by value that is
not known - leaves the entry point UNSIZED, and it is listed at the end
of the generated file rather than guessed.

AND THE RESOLVER IS CHECKED BEFORE IT IS TRUSTED: every entry point the
hand-written spec files already carry has known argument bytes, and the
resolver's answer for each is compared with it. A disagreement is printed
and fails the run, because a resolver that is wrong about one of those is
wrong about stubs nobody will notice until a stack is.

Only modules that already have a spec file get stubs. A module the kernel
does not provide - DDEML, COMMCTRL - is a real library on somebody's disk,
and the kernel's own modules are resolved first, so a stub module would
shadow it.

Writes spec/stubs.spec, src/kernel/stubs_gen.c and include/stubs_gen.h.
Run `make stubs`, then `make thunks`. Needs Open Watcom's headers
($WATCOM/h/win, default /opt/watcom).

Usage: python3 tools/mkstubs.py
"""

import glob
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
WATCOM = os.environ.get('WATCOM', '/opt/watcom')
HDIR = os.path.join(WATCOM, 'h', 'win')

# Headers for 32-bit code (_win386.h is Watcom's 386 extender) say
# nothing about a 16-bit stack.
SKIP_HEADERS = {'_win386.h', 'win386.h'}

# Modules that are this project's own rather than Windows'.
OUR_MODULES = {'WIN311', 'PDF', 'IPP', 'WLAN', 'UPDATE', 'PWLIST', 'STUBS'}

# What a base type occupies on the 16-bit stack: PASCAL pushes words, so a
# char is two bytes.
BASE = {
    'void': 0, 'char': 2, 'short': 2, 'int': 2, 'unsigned': 2,
    'signed': 2, 'long': 4, 'float': 4, 'double': 8,
}

# Structs a Win16 API passes BY VALUE. Measured from the declarations: two
# ints each.
BYVAL = {'POINT': 4, 'tagPOINT': 4, 'SIZE': 4, 'tagSIZE': 4}

CONV = r'(?:WINAPI|CALLBACK|FAR\s+PASCAL|PASCAL\s+FAR|__far\s+__pascal|' \
       r'_far\s+_pascal|PASCAL|_pascal|__pascal)'
PROTO = re.compile(r'^(?P<ret>[\w\s\*]+?)\s+' + CONV +
                   r'\s+(?P<name>\w+)\s*\((?P<args>.*)\)\s*$', re.S)
FAR_RE = re.compile(r'\b(?:FAR|__far|_far|far|CALLBACK|WINAPI)\b')
NEAR_RE = re.compile(r'\b(?:NEAR|__near|_near|near)\b')
QUALS = {'const', 'volatile', 'struct', 'union', 'enum', 'register',
         'extern', 'CONST', 'huge', '__huge', '_huge', 'HUGE'}


def strip_source(text):
    text = re.sub(r'/\*.*?\*/', ' ', text, flags=re.S)
    text = re.sub(r'//[^\n]*', ' ', text)
    # The whole of a header sits inside `extern "C" {` for C++; that
    # brace is not a body.
    text = re.sub(r'extern\s+"C"\s*\{', ' ', text)
    lines = []
    for ln in text.split('\n'):
        if ln.lstrip().startswith('#'):
            continue
        lines.append(ln)
    return '\n'.join(lines)


def statements(text):
    """Top-level statements, split at semicolons outside braces."""
    out, depth, cur = [], 0, []
    for ch in text:
        if ch == '{':
            depth += 1
        elif ch == '}':
            depth = max(0, depth - 1)
        if ch == ';' and depth == 0:
            out.append(''.join(cur).strip())
            cur = []
        else:
            cur.append(ch)
    return out


class Types:
    def __init__(self):
        self.td = {}            # name -> type string, or ('size', n)

    def add_typedef(self, stmt):
        body = stmt[len('typedef'):].strip()
        # A function pointer: typedef RET (CALLBACK *NAME)(...)
        m = re.match(r'.*\(\s*([^()*]*)\*\s*(\w+)\s*\)\s*\(.*\)\s*$', body,
                     re.S)
        if m:
            q = m.group(1)
            if FAR_RE.search(q):
                self.td[m.group(2)] = ('size', 4)
            elif NEAR_RE.search(q):
                self.td[m.group(2)] = ('size', 2)
            return
        # A struct or union with a body: the declarators follow the brace.
        if '{' in body:
            head, _, tail = body.rpartition('}')
            decls = tail
            base = None
            for name in decls.split(','):
                name = name.strip()
                if not name:
                    continue
                if '*' in name:
                    ident = name.replace('*', ' ').split()[-1]
                    if FAR_RE.search(name):
                        self.td[ident] = ('size', 4)
                    elif NEAR_RE.search(name):
                        self.td[ident] = ('size', 2)
                else:
                    ident = name.split()[-1]
                    if body.lstrip().startswith('enum'):
                        self.td[ident] = ('size', 2)     # an enum is an int
                    elif ident in BYVAL:
                        self.td[ident] = ('size', BYVAL[ident])
                    else:
                        self.td[ident] = ('struct', ident)
            return
        # A plain typedef: base type then declarators.
        parts = [p.strip() for p in body.split(',')]
        first = parts[0]
        m = re.match(r'^(.*?)((?:\b(?:FAR|NEAR|__far|__near|_far|_near)\b\s*)?'
                     r'\**\s*\w+)$', first, re.S)
        if not m:
            return
        base = m.group(1).strip()
        if not base:
            return
        for decl in [m.group(2)] + parts[1:]:
            decl = decl.strip()
            ident = re.findall(r'\w+', decl)
            if not ident:
                continue
            ident = ident[-1]
            ptr = decl[:len(decl) - len(ident)].strip()
            self.td[ident] = (base + ' ' + ptr).strip()

    def size(self, t, depth=0):
        """Bytes on the 16-bit stack, or None when not certain."""
        if depth > 20:
            return None
        t = t.strip()
        if '[' in t:
            return None
        if '*' in t:
            before = t[:t.rindex('*')]
            if FAR_RE.search(before) and not NEAR_RE.search(before):
                return 4
            if NEAR_RE.search(before):
                return 2
            # A bare pointer through a typedef that is itself far is still
            # model-dependent at this star; not certain.
            return None
        toks = [w for w in re.findall(r'\w+', t) if w not in QUALS
                and not FAR_RE.fullmatch(w) and not NEAR_RE.fullmatch(w)]
        if not toks:
            return None
        if all(w in BASE for w in toks):
            if 'long' in toks:
                return 4 if 'double' not in toks else None
            if 'double' in toks:
                return 8
            if 'float' in toks:
                return 4
            if toks == ['void']:
                return 0
            return 2
        if len(toks) == 1:
            n = toks[0]
            if n in BYVAL:
                return BYVAL[n]
            v = self.td.get(n)
            if v is None:
                return None
            if isinstance(v, tuple):
                return v[1] if v[0] == 'size' else None
            return self.size(v, depth + 1)
        return None

    def arg_size(self, a):
        s = self.size(a)
        if s is None:
            # Perhaps the last word is a parameter name.
            words = re.findall(r'\w+', a)
            if len(words) >= 2 and not a.rstrip().endswith('*'):
                s = self.size(a[:a.rstrip().rfind(words[-1])])
        return s


def split_args(s):
    out, depth, cur = [], 0, []
    for ch in s:
        if ch == '(':
            depth += 1
        elif ch == ')':
            depth -= 1
        if ch == ',' and depth == 0:
            out.append(''.join(cur).strip())
            cur = []
        else:
            cur.append(ch)
    if ''.join(cur).strip():
        out.append(''.join(cur).strip())
    return out


def read_headers():
    types = Types()
    protos = {}
    stmts = []
    for path in sorted(glob.glob(os.path.join(HDIR, '*.h'))):
        if os.path.basename(path) in SKIP_HEADERS:
            continue
        text = strip_source(open(path, encoding='latin-1').read())
        for st in statements(text):
            st = ' '.join(st.split())
            m = re.match(r'^.*DECLARE_HANDLE(32)?\s*\(\s*(\w+)\s*\)$', st)
            if m:
                types.td[m.group(2)] = ('size', 4 if m.group(1) else 2)
                continue
            if st.startswith('typedef'):
                types.add_typedef(st)
                continue
            stmts.append(st)
    for st in stmts:
        m = PROTO.match(st)
        if not m:
            continue
        name = m.group('name')
        ret = m.group('ret').replace('extern', '').strip()
        args = m.group('args').strip()
        protos.setdefault(name.upper(), (ret, args, name))
    return types, protos


def size_proto(types, ret, args):
    """(ret kind, [arg sizes]) or (None, reason)."""
    if '...' in args:
        return None, 'variable arguments'
    rs = types.size(ret)
    if rs is None:
        return None, 'return type %r' % ret
    sizes = []
    for a in split_args(args):
        if a in ('void', 'VOID', ''):
            continue
        s = types.arg_size(a)
        if s is None or s == 0:
            return None, 'argument %r' % a
        sizes.append(s)
    kind = 'void' if rs == 0 else ('word' if rs <= 2 else
                                   ('dword' if rs == 4 else None))
    if kind is None:
        return None, 'return of %d bytes' % rs
    return kind, sizes


def read_names():
    text = open(os.path.join(ROOT, 'src/kernel/win16names_gen.c')).read()
    return [(m.group(1), int(m.group(2)), m.group(3)) for m in
            re.finditer(r'\{ "(\w+)", (\d+), "([^"]+)" \}', text)]


ARG_SIZE = {'w': 2, 'i': 2, 'b': 2, 'd': 4, 'l': 4, 'p': 4}


def read_specs():
    have = {}
    for path in sorted(glob.glob(os.path.join(ROOT, 'spec', '*.spec'))):
        if os.path.basename(path) == 'stubs.spec':
            continue
        module = os.path.splitext(os.path.basename(path))[0].upper()
        for raw in open(path):
            parts = raw.split('#')[0].split()
            if len(parts) == 2 and parts[0] == '@module':
                module = parts[1].upper()
                continue
            if len(parts) != 5:
                continue
            args = '' if parts[2] == '-' else parts[2]
            # A `regs` entry reads its own stack, so its column says
            # nothing about the bytes; None keeps it out of the check.
            nbytes = None if parts[3] == 'regs' else \
                sum(ARG_SIZE[a] for a in args)
            have[(module, int(parts[0]))] = (parts[1], nbytes)
    return have


def read_retf():
    """(module, ordinal) -> argument bytes, read off the module's own
    `retf N` by tools/retfscan.py, for entry points with no prototype."""
    out = {}
    path = os.path.join(ROOT, 'spec', 'retf_gen.txt')
    if not os.path.exists(path):
        return out
    for raw in open(path):
        parts = raw.split('#')[0].split()
        if len(parts) == 4:
            out[(parts[0], int(parts[1]))] = int(parts[3])
    return out


def main():
    if not os.path.isdir(HDIR):
        raise SystemExit('mkstubs: no headers at %s - set WATCOM' % HDIR)
    types, protos = read_headers()
    names = read_names()
    retf = read_retf()
    have = read_specs()
    modules = {m for (m, _) in have} - OUR_MODULES

    # The control: what the resolver says about entry points whose bytes
    # are already known.
    checked, wrong = 0, []
    for (mod, ordinal), (name, nbytes) in sorted(have.items()):
        p = protos.get(name)
        if not p or nbytes is None:
            continue
        kind, sizes = size_proto(types, p[0], p[1])
        if kind is None:
            continue
        checked += 1
        if sum(sizes) != nbytes:
            wrong.append('%s.%s: the spec says %d bytes, the header %d (%s)'
                         % (mod, name, nbytes, sum(sizes), p[1]))
    print('mkstubs: the resolver agrees with %d of %d entry points the spec '
          'files size' % (checked - len(wrong), checked))
    for w in wrong:
        print('  ' + w)
    if wrong:
        raise SystemExit('mkstubs: the resolver disagrees with the spec; '
                         'nothing written')

    stubs, unsized = [], []
    for mod, ordinal, name in names:
        if mod not in modules or (mod, ordinal) in have:
            continue
        if name.startswith('__') or name.startswith('@'):
            continue
        p = protos.get(name)
        if not p:
            # No prototype: the module's own `retf N` sizes it, as words,
            # and it answers DX:AX nought, which covers a word return too.
            n = retf.get((mod, ordinal))
            if n is None:
                unsized.append((mod, ordinal, name,
                                'no prototype in the SDK, and its retf '
                                'could not be read'))
            else:
                stubs.append((mod, ordinal, name, 'dword', [2] * (n // 2),
                              'retf'))
            continue
        kind, sizes = size_proto(types, p[0], p[1])
        if kind is None:
            unsized.append((mod, ordinal, name, sizes))
            continue
        stubs.append((mod, ordinal, name, kind, sizes, p[2]))

    write_spec(stubs, unsized)
    write_c(stubs)
    print('mkstubs: %d stubs in %d modules, %d left unsized'
          % (len(stubs), len({s[0] for s in stubs}), len(unsized)))


def letters(sizes):
    out = ''
    for s in sizes:
        out += {2: 'w', 4: 'd', 8: 'dd'}[s]
    return out or '-'


def handler(mod, ordinal):
    return 'Stub_%s_%d' % (mod, ordinal)


CTYPE = {'void': 'void', 'word': 'WORD', 'dword': 'DWORD'}
PTYPE = {'w': 'WORD', 'd': 'DWORD'}


def write_spec(stubs, unsized):
    out = ['# stubs.spec - GENERATED by tools/mkstubs.py, do not hand-edit.',
           '#',
           '# Every entry point the vendor\'s import libraries name, in a',
           '# module this kernel is, that no other spec file answers: each',
           '# one answers zero and says so in the log the first time it is',
           '# called. The argument bytes come from the vendor\'s SDK headers,',
           '# or, where they give no prototype, from the `retf N` that ends',
           '# the function in the module\'s own code - spec/retf_gen.txt.',
           '# An entry point given a real implementation moves to its',
           '# module\'s own spec file, and `make stubs` drops it from here.',
           '']
    cur = None
    for mod, ordinal, name, kind, sizes, _ in sorted(stubs):
        if mod != cur:
            out.append('')
            out.append('@module %s' % mod)
            cur = mod
        out.append('%-5d %-24s %-10s %-6s %s' % (ordinal, name,
                   letters(sizes), kind, handler(mod, ordinal)))
    out.append('')
    out.append('# Not stubbed, because the size of an argument or the return')
    out.append('# could not be read with certainty, or there is no prototype:')
    for mod, ordinal, name, why in sorted(unsized):
        out.append('#   %s.%d %s - %s' % (mod, ordinal, name, why))
    open(os.path.join(ROOT, 'spec', 'stubs.spec'), 'w',
         newline='\n').write('\n'.join(out) + '\n')


def signature(kind, sizes, name):
    params = []
    for i, c in enumerate(letters(sizes).replace('-', '')):
        params.append('%s a%d' % (PTYPE[c], i))
    return '%s %s(%s)' % (CTYPE[kind], name, ', '.join(params) or 'void')


def write_c(stubs):
    h = ['/* stubs_gen.h - GENERATED by tools/mkstubs.py, do not hand-edit. */',
         '#ifndef WIN311_STUBS_GEN_H', '#define WIN311_STUBS_GEN_H', '',
         '#include "types.h"', '']
    c = ['/*', ' * stubs_gen.c - GENERATED by tools/mkstubs.py, do not '
         'hand-edit.', ' *',
         ' * One function per entry point in spec/stubs.spec: it ignores its',
         ' * arguments, answers zero, and has w16_stub_hit say so once.',
         ' */', '', '#include "types.h"', '#include "win16.h"',
         '#include "stubs_gen.h"', '',
         'static uint8_t g_seen[%d];' % max(1, len(stubs)), '']
    for i, (mod, ordinal, name, kind, sizes, _) in enumerate(sorted(stubs)):
        sig = signature(kind, sizes, handler(mod, ordinal))
        h.append(sig + ';')
        c.append(sig)
        c.append('{')
        for j in range(len(letters(sizes).replace('-', ''))):
            c.append('    (void)a%d;' % j)
        c.append('    w16_stub_hit("%s", "%s", &g_seen[%d]);' % (mod, name, i))
        if kind != 'void':
            c.append('    return 0;')
        c.append('}')
        c.append('')
    h += ['', '#endif', '']
    open(os.path.join(ROOT, 'include', 'stubs_gen.h'), 'w',
         newline='\n').write('\n'.join(h))
    open(os.path.join(ROOT, 'src', 'kernel', 'stubs_gen.c'), 'w',
         newline='\n').write('\n'.join(c))


if __name__ == '__main__':
    main()
