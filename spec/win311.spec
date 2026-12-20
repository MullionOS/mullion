# win311.spec - Win16 API entry points for the WIN311 test module.
#
# This file is the source of truth for the thunks. tools/mkthunk.py turns it
# into the 16-bit stubs and the dispatch table; nothing here is written by
# hand on the other side (decision 6).
#
# Columns:
#   ordinal   the module's export ordinal, what IMPORTORDINAL fixups name
#   name      the export name, what IMPORTNAME fixups name
#   args      argument types, in declaration order, left to right:
#               w  WORD          2 bytes
#               d  DWORD / LONG  4 bytes
#               p  far pointer   4 bytes, selector in the high word
#               -  no arguments
#   returns   void, word, or dword. word comes back in AX, dword in DX:AX
#   handler   the C function that implements it
#
# PASCAL convention throughout: arguments are pushed left to right and the
# callee cleans the stack, so the generated stub ends in a retf sized to the
# argument bytes. Get that number wrong and the caller's stack is corrupt in
# a way that shows up somewhere else entirely.

1   GETVERSION   -     dword   Win16GetVersion
2   TESTADD      ww    word    Win16TestAdd
3   TESTSTRING   p     word    Win16TestString
4   TESTLONG     d     dword   Win16TestLong
5   TESTBEEP     -     void    Win16TestBeep

# The file API. These sit on the VFS rather than being it: everything here
# speaks drive letters and 8.3 names because that is all a Win16 caller can
# express, and nothing below this line knows which filesystem answered.
6   LOPEN        pw    word    Win16LOpen
7   LCLOSE       w     word    Win16LClose
8   LREAD        wpw   word    Win16LRead
9   LLSEEK       wdw   dword   Win16LSeek
10  OPENFILE     ppw   word    Win16OpenFile
11  GETDRIVETYPE w     word    Win16GetDriveType

# Writing, from milestone 12.4. _lcreat's second argument is the attribute
# byte DOS used, not a mode: 0 is an ordinary file, 1 read-only, 2 hidden,
# 4 system. A volume that declines to be written says so here rather than
# at the first _lwrite, which is what the real one did too.
12  LCREAT       pw    word    Win16LCreat
13  LWRITE       wpw   word    Win16LWrite

# The universal thunk's 16-bit callback, Win32s stage 4 (w32ut.c): what a
# Win32s program's 16-bit library calls to reach the 32-bit side. Handed
# to the library's init routine by UTRegister; nothing imports it.
14  UT16CALLBACK pdp   dword   W16UTCallback
