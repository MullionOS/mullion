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

# ---- stage 3: windows, their procedures and the message loop, over the
# ---- Win16 USER, in w32user.c
RegisterClassA     4  W32RegisterClassA
RegisterClassExA   4  W32RegisterClassExA
CreateWindowExA   48  W32CreateWindowExA
DefWindowProcA    16  W32DefWindowProcA
CallWindowProcA   20  W32CallWindowProcA
ShowWindow         8  W32ShowWindow
UpdateWindow       4  W32UpdateWindow
DestroyWindow      4  W32DestroyWindow
PostQuitMessage    4  W32PostQuitMessage
SendMessageA      16  W32SendMessageA
PostMessageA      16  W32PostMessageA
GetMessageA       16  W32GetMessageA
PeekMessageA      20  W32PeekMessageA
TranslateMessage   4  W32TranslateMessage
DispatchMessageA   4  W32DispatchMessageA
SetWindowTextA     8  W32SetWindowTextA
GetWindowTextA    12  W32GetWindowTextA
GetClientRect      8  W32GetClientRect
GetWindowRect      8  W32GetWindowRect
InvalidateRect    12  W32InvalidateRect
BeginPaint         8  W32BeginPaint
EndPaint           8  W32EndPaint
GetDC              4  W32GetDC
ReleaseDC          8  W32ReleaseDC
LoadCursorA        8  W32LoadCursorA
LoadIconA          8  W32LoadIconA
FillRect          12  W32FillRect
GetWindowLongA     8  W32GetWindowLongA
SetWindowLongA    12  W32SetWindowLongA
