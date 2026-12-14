# user32.spec - Win32 USER32 entry points, Win32s stage 1.
#
# Win32 imports by NAME, so there are no ordinals here: a line is the
# exported name, the bytes the stub's `ret N` cleans - stdcall, the callee
# cleans, four bytes an argument - and the handler, which is handed the
# arguments as 32-bit words read straight off the caller's stack, first
# argument first. tools/mkthunk32.py turns these into thunk32_gen.c.
module USER32

MessageBoxA       16  W32MessageBoxA
CharUpperA         4  W32CharUpperA
GetSystemMetrics   4  W32GetSystemMetrics
