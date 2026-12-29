#!/usr/bin/env python3
"""
mkthunk.py - generate the Win16 thunks and dispatch table from spec files.

Reads spec/*.spec and writes two files:

  src/kernel/thunks_gen.S     the 16-bit stubs, one per entry point
  src/kernel/thunktab_gen.c   the dispatch table and argument forwarders

Both are generated and checked in, the way the font bitmap is. Editing
either by hand puts it out of step with the spec, which is the only thing
that is supposed to define an API entry point (decision 6).

Each stub is eight bytes of 16-bit code:

    mov ax, <index>     ; which entry, an index into the table
    int 30h             ; into the kernel
    retf <argbytes>     ; PASCAL: the callee cleans the stack

The index is a flat index across every module rather than the module's own
ordinal, so the kernel needs one table rather than one per module. The
ordinal is kept in the table because that is what a relocation asks for.

The generated table includes user.h and gdi.h, which is not tidiness: it
means the prototype this file emits for each handler is checked against
the real declaration by the compiler. A spec line whose types are wrong
then fails the build rather than silently misreading the caller's stack -
and misreading a 16-bit stack does not crash, it produces a plausible
wrong number.

Usage: python3 tools/mkthunk.py spec/*.spec
"""

import sys
import os
import glob

#
# An argument type says three things: how many bytes it occupies on the
# 16-bit stack, what C type the implementation declares, and how to widen
# the one into the other.
#
# The distinction between 'w' and 'i' is the whole reason this table has
# more than three rows. **Win16's int is SIXTEEN bits and ours is
# thirty-two**, so a coordinate arrives as two bytes and has to be
# SIGN-extended to reach a C function that declares int - and a negative
# coordinate is ordinary, not an edge case: a window scrolled off the left
# of the screen has one. Reading it as a WORD turns -1 into 65535, which
# is not a crash and not a diagnosable wrong answer, it is a rectangle in
# the wrong place.
#
ARG_SIZE = {'w': 2, 'i': 2, 'b': 2, 'd': 4, 'l': 4, 'p': 4}
ARG_CTYPE = {'w': 'WORD', 'i': 'int', 'b': 'BOOL', 'd': 'DWORD',
             'l': 'LONG', 'p': 'DWORD'}
ARG_READ = {
    'w': 'rd16(%s)',
    'i': '(int)(int16_t)rd16(%s)',
    'b': '(BOOL)rd16(%s)',
    'd': 'rd32(%s)',
    'l': '(LONG)rd32(%s)',
    'p': 'rd32(%s)',
}

RET_VOID, RET_WORD, RET_DWORD, RET_REGS = 0, 1, 2, 3

#
# A return type likewise says two things: which registers carry it back -
# AX alone, or DX:AX - and what the implementation declares. Those are not
# the same question. BOOL and WORD both come back in AX and are int16_t
# and uint16_t, so a generated prototype that used one for the other would
# CONFLICT with the real declaration and fail to compile, which is the
# point: the spec and the C are checked against each other by the compiler
# rather than by whoever wrote the spec line.
#
RET_SPEC = {
    'void':  (RET_VOID,  'void'),
    'word':  (RET_WORD,  'WORD'),
    'bool':  (RET_WORD,  'BOOL'),
    'int':   (RET_WORD,  'int'),
    'dword': (RET_DWORD, 'DWORD'),
    'long':  (RET_DWORD, 'LONG'),

    #
    # `regs` is the escape hatch, and there is exactly one thing in the
    # Win16 API that needs it. **InitTask does not return a value, it
    # returns SIX**: AX says whether it worked, DI is the instance, SI
    # the previous instance, ES:BX the command line, DX the nCmdShow the
    # program was started with, and CX the stack limit. Every C startup
    # of the era reads them straight out of the registers.
    #
    # A handler declared this way takes the interrupt frame and writes
    # what it likes into it; the dispatcher does not touch RAX
    # afterwards, because the handler has already said what it should
    # be.
    #
    'regs':  (RET_REGS,  'void'),
}


class Entry(object):
    def __init__(self, module, ordinal, name, args, ret, rettype, handler):
        self.module = module
        self.ordinal = ordinal
        self.name = name
        self.args = args
        self.ret = ret
        self.rettype = rettype
        self.handler = handler

    @property
    def argbytes(self):
        return sum(ARG_SIZE[a] for a in self.args)

    @property
    def symbol(self):
        return 'thunk_%s_%d' % (self.module, self.ordinal)


def parse(path):
    module = os.path.splitext(os.path.basename(path))[0].upper()
    entries = []

    for lineno, raw in enumerate(open(path), 1):
        line = raw.split('#')[0].strip()
        if not line:
            continue

        parts = line.split()
        # `@module NAME` switches the module the lines after it belong
        # to, so that one generated file - spec/stubs.spec - can carry
        # entries for every module rather than one file each.
        if len(parts) == 2 and parts[0] == '@module':
            module = parts[1].upper()
            continue
        if len(parts) != 5:
            raise SystemExit('%s:%d: expected 5 columns, got %d'
                             % (path, lineno, len(parts)))

        ordinal, name, args, ret, handler = parts

        if args == '-':
            args = ''
        for a in args:
            if a not in ARG_SIZE:
                raise SystemExit('%s:%d: unknown argument type %r'
                                 % (path, lineno, a))
        if ret not in RET_SPEC:
            raise SystemExit('%s:%d: unknown return type %r'
                             % (path, lineno, ret))

        abi, ctype = RET_SPEC[ret]
        entries.append(Entry(module, int(ordinal), name, args,
                             abi, ctype, handler))

    return entries


def emit_stubs(path, entries):
    out = []
    out.append('/*')
    out.append(' * thunks_gen.S - 16-bit thunk stubs.')
    out.append(' *')
    out.append(' * GENERATED by tools/mkthunk.py from the spec files. Do not edit: add')
    out.append(' * or change an entry point in the spec file and regenerate, or the stubs')
    out.append(' * and the table stop agreeing about what lives at which index.')
    out.append(' *')
    out.append(' * These are the far targets an import fixup resolves to. The kernel')
    out.append(' * points one 16-bit LDT code descriptor at the whole block, so a thunk')
    out.append(' * address is that selector and the offset of the stub within it.')
    out.append(' */')
    out.append('')
    out.append('.code16')
    out.append('.section .thunk16, "ax"')
    out.append('')
    out.append('.global thunk16_base')
    out.append('thunk16_base:')
    out.append('')
    out.append('/*')
    out.append(' * Where 16-bit code returns to when the kernel called into it. The far')
    out.append(' * return lands here and this hands control back to win16_enter.')
    out.append(' */')
    out.append('.global thunk16_return')
    out.append('thunk16_return:')
    out.append('    int $0x31')
    out.append('')

    for index, e in enumerate(entries):
        out.append('/* %s.%d %s(%s), %d argument bytes */'
                   % (e.module, e.ordinal, e.name,
                      ','.join(e.args) if e.args else 'void', e.argbytes))
        out.append('.global %s' % e.symbol)
        out.append('%s:' % e.symbol)
        # A register-convention entry needs the caller's AX, which the
        # index is about to overwrite: the dispatcher pops this back
        # into the frame. See win16_dispatch.
        if e.ret == RET_REGS:
            out.append('    pushw %ax')
        out.append('    movw $%d, %%ax' % index)
        out.append('    int  $0x30')
        if e.argbytes:
            out.append('    lret $%d' % e.argbytes)
        else:
            out.append('    lret')
        out.append('')

    out.append('.global thunk16_end')
    out.append('thunk16_end:')
    out.append('')

    with open(path, 'w', newline='\n') as f:
        f.write('\n'.join(out))


def emit_table(path, entries):
    out = []
    out.append('/*')
    out.append(' * thunktab_gen.c - the Win16 dispatch table.')
    out.append(' *')
    out.append(' * GENERATED by tools/mkthunk.py from the spec files. Do not edit.')
    out.append(' *')
    out.append(' * Each forwarder pulls its arguments off the caller\'s 16-bit stack and')
    out.append(' * calls the implementation with a normal C signature. PASCAL pushes')
    out.append(' * left to right, so the LAST declared argument is nearest the top of')
    out.append(' * the stack and the first is furthest away.')
    out.append(' */')
    out.append('')
    #
    # Every header that declares something a spec file can name. A handler
    # whose real declaration is NOT in one of these gets no check at all -
    # the extern emitted below is then the only declaration in scope and
    # agrees with itself by construction. So a new subsystem exposed
    # through a spec file belongs on this list.
    #
    out.append('#include "win16.h"')
    out.append('#include "user.h"')
    out.append('#include "gdi.h"')
    out.append('#include "window.h"')
    out.append('#include "scroll.h"')
    out.append('#include "win16kernel.h"')
    out.append('#include "icon.h"')
    out.append('#include "dib.h"')
    out.append('#include "voice.h"')
    out.append('#include "mdi.h"')
    out.append('#include "region.h"')
    out.append('#include "cursor.h"')
    out.append('#include "ps2.h"')
    out.append('#include "winexec.h"')
    out.append('#include "dialog.h"')
    out.append('#include "mmsys.h"')
    out.append('#include "midi.h"')
    out.append('#include "mci.h"')
    out.append('#include "wing.h"')
    out.append('#include "mmio.h"')
    out.append('#include "olesvr.h"')
    out.append('#include "olecli.h"')
    out.append('#include "shellexec.h"')
    out.append('#include "toolhelp.h"')
    out.append('#include "sysexit.h"')
    out.append('#include "lzexpand.h"')
    out.append('#include "ver.h"')
    out.append('#include "wlan.h"')
    out.append('#include "update.h"')
    out.append('#include "acpi.h"')
    out.append('#include "pwl.h"')
    out.append('#include "smbsrv.h"')
    out.append('#include "winsock16.h"')
    out.append('#include "ddeml16.h"')
    out.append('#include "prdlg.h"')
    out.append('#include "stubs_gen.h"')
    out.append('')
    out.append('static WORD rd16(const uint8_t *p)')
    out.append('{')
    out.append('    return (WORD)(p[0] | ((WORD)p[1] << 8));')
    out.append('}')
    out.append('')
    out.append('static DWORD rd32(const uint8_t *p)')
    out.append('{')
    out.append('    return (DWORD)p[0] | ((DWORD)p[1] << 8)')
    out.append('         | ((DWORD)p[2] << 16) | ((DWORD)p[3] << 24);')
    out.append('}')
    out.append('')

    # Implementation prototypes, so a spec that disagrees with the C fails
    # to compile rather than corrupting the stack at run time.
    for e in entries:
        if e.ret == RET_REGS:
            out.append('extern void %s(struct regs *r);' % e.handler)
            continue
        params = ', '.join(ARG_CTYPE[a] for a in e.args) if e.args else 'void'
        out.append('extern %s %s(%s);' % (e.rettype, e.handler, params))
    out.append('')

    for e in entries:
        out.append('static DWORD fwd_%s_%d(struct regs *r, const uint8_t *a)'
                   % (e.module, e.ordinal))
        out.append('{')
        # A register-convention handler reads its arguments off the stack
        # itself - Catch and Throw do - so none are unpacked for it.
        if not e.args or e.ret == RET_REGS:
            out.append('    (void)a;')
        if e.ret != RET_REGS:
            out.append('    (void)r;')

        offset = e.argbytes
        names = []
        for i, a in enumerate(e.args if e.ret != RET_REGS else []):
            offset -= ARG_SIZE[a]
            out.append('    %s a%d = %s;'
                       % (ARG_CTYPE[a], i,
                          ARG_READ[a] % ('a + %d' % offset)))
            names.append('a%d' % i)

        if e.ret == RET_REGS:
            out.append('    %s(r);' % e.handler)
            out.append('    return 0;')
        else:
            call = '%s(%s)' % (e.handler, ', '.join(names))
            if e.ret == RET_VOID:
                out.append('    %s;' % call)
                out.append('    return 0;')
            else:
                out.append('    return (DWORD)%s;' % call)
        out.append('}')
        out.append('')

    for e in entries:
        out.append('extern char %s[];' % e.symbol)
    out.append('')

    out.append('const struct win16_entry g_win16_entries[] = {')
    for e in entries:
        out.append('    { "%s", %d, "%s", %d, %d, fwd_%s_%d, %s },'
                   % (e.module, e.ordinal, e.name, e.argbytes, e.ret,
                      e.module, e.ordinal, e.symbol))
    out.append('};')
    out.append('')
    out.append('const int g_win16_count = %d;' % len(entries))
    out.append('')

    with open(path, 'w', newline='\n') as f:
        f.write('\n'.join(out))


def main():
    paths = sys.argv[1:]
    if not paths:
        paths = sorted(glob.glob('spec/*.spec'))
    if not paths:
        raise SystemExit('mkthunk: no spec files')

    entries = []
    for p in sorted(paths):
        entries.extend(parse(p))

    emit_stubs('src/kernel/thunks_gen.S', entries)
    emit_table('src/kernel/thunktab_gen.c', entries)
    print('mkthunk: %d entry points from %d spec file(s)'
          % (len(entries), len(paths)))


if __name__ == '__main__':
    main()
