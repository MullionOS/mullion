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

# ---- what Photoshop asks that is the native function of the same name,
# ---- its arguments as they are: `=Name` generates the call
BringWindowToTop     4  =BringWindowToTop
CheckDlgButton      12  =CheckDlgButton
DrawIcon            16  =DrawIcon
CheckRadioButton    16  =CheckRadioButton
CloseClipboard       0  =CloseClipboard
CreateMenu           0  =CreateMenu
CreatePopupMenu      0  =CreatePopupMenu
DeleteMenu          12  =DeleteMenu
DestroyMenu          4  =DestroyMenu
EmptyClipboard       0  =EmptyClipboard
EnableWindow         8  =EnableWindow
EndDialog            8  =EndDialog
GetActiveWindow      0  =GetActiveWindow
GetAsyncKeyState     4  =GetAsyncKeyState
GetCapture           0  =GetCapture
GetClipboardOwner    0  =GetClipboardOwner
GetDesktopWindow     0  =GetDesktopWindow
GetDialogBaseUnits   0  =GetDialogBaseUnits
GetDlgCtrlID         4  =GetDlgCtrlID
GetDlgItem           8  =GetDlgItem
GetFocus             0  =GetFocus
GetKeyState          4  =GetKeyState
GetMenu              4  =GetMenu
GetMenuItemCount     4  =GetMenuItemCount
GetMenuItemID        8  =GetMenuItemID
GetMenuState        12  =GetMenuState
GetNextDlgGroupItem 12  =GetNextDlgGroupItem
GetNextDlgTabItem   12  =GetNextDlgTabItem
GetParent            4  =GetParent
GetScrollPos         8  =GetScrollPos
GetSubMenu           8  =GetSubMenu
GetSystemMenu        8  =GetSystemMenu
GetWindow            8  =GetWindow
GetWindowDC          4  =GetWindowDC
GetWindowWord        8  =GetWindowWord
IsClipboardFormatAvailable 4 =IsClipboardFormatAvailable
IsDlgButtonChecked   8  =IsDlgButtonChecked
IsIconic             4  =IsIconic
IsWindow             4  =IsWindow
IsWindowEnabled      4  =IsWindowEnabled
IsWindowVisible      4  =IsWindowVisible
IsZoomed             4  =IsZoomed
OpenClipboard        4  =OpenClipboard
ReleaseCapture       0  =ReleaseCapture/v
RemoveMenu          12  =RemoveMenu
SetActiveWindow      4  =SetActiveWindow
SetCapture           4  =SetCapture
SetDlgItemInt       16  =SetDlgItemInt
SetFocus             4  =SetFocus
SetMenu              8  =SetMenu
SetScrollPos        16  =SetScrollPos
SetScrollRange      20  =SetScrollRange
SetWindowWord       12  =SetWindowWord
InvalidateRgn       12  =InvalidateRgn/v

# ---- Win16 handlers whose arguments are all scalars, the same call
CheckMenuItem       12  =W16CheckMenuItem
EnableMenuItem      12  =W16EnableMenuItem
DrawMenuBar          4  =W16DrawMenuBar
GetCursor            0  =W16GetCursor
SetCursor            4  =W16SetCursor
GetSysColor          4  =W16GetSysColor
KillTimer            8  =W16KillTimer
SetParent            8  =W16SetParent
MessageBeep          4  =W16MessageBeep/v
SetWindowPos        28  =W16SetWindowPos
GetTopWindow         4  =W16GetTopWindow
SetCursorPos         8  =W16SetCursorPos
GetLastActivePopup   4  =W16GetLastActivePopup
GetMessageTime       0  =W16GetMessageTime
GetQueueStatus       4  =W16GetQueueStatus
GetUpdateRgn        12  =W16GetUpdateRgn

# ---- written by hand, in w32user.c and w32user2.c
IsDialogMessageA     8  W32IsDialogMessageA
TranslateAcceleratorA 12 W32TranslateAcceleratorA
TranslateMDISysAccel 8  W32TranslateMDISysAccel
DefFrameProcA       20  W32DefFrameProcA
DefMDIChildProcA    16  W32DefMDIChildProcA
SendDlgItemMessageA 20  W32SendDlgItemMessageA
SetRect             20  W32SetRect
SetRectEmpty         4  W32SetRectEmpty
IsRectEmpty          4  W32IsRectEmpty
OffsetRect          12  W32OffsetRect
InflateRect         12  W32InflateRect
IntersectRect       12  W32IntersectRect
UnionRect           12  W32UnionRect
PtInRect            12  W32PtInRect
ClientToScreen       8  W32ClientToScreen
ScreenToClient       8  W32ScreenToClient
GetCursorPos         4  W32GetCursorPos
WindowFromPoint      8  W32WindowFromPoint
GetUpdateRect       12  W32GetUpdateRect
ValidateRect         8  W32ValidateRect
DrawFocusRect        8  W32DrawFocusRect
FrameRect           12  W32FrameRect
InvertRect           8  W32InvertRect
DrawTextA           20  W32DrawTextA
RedrawWindow        16  W32RedrawWindow
ScrollWindow        20  W32ScrollWindow
GetWindowPlacement   8  W32GetWindowPlacement
AppendMenuA         16  W32AppendMenuA
InsertMenuA         20  W32InsertMenuA
ModifyMenuA         20  W32ModifyMenuA
GetMenuStringA      20  W32GetMenuStringA
TrackPopupMenu      28  W32TrackPopupMenu
GetDlgItemTextA     16  W32GetDlgItemTextA
SetDlgItemTextA     12  W32SetDlgItemTextA
GetClassNameA       12  W32GetClassNameA
FindWindowA          8  W32FindWindowA
UnregisterClassA     8  W32UnregisterClassA
RegisterWindowMessageA 4 W32RegisterWindowMessageA
RegisterClipboardFormatA 4 W32RegisterClipboardFormatA
GetPropA             8  W32GetPropA
SetPropA            12  W32SetPropA
RemovePropA          8  W32RemovePropA
GetScrollRange      16  W32GetScrollRange
SetTimer            16  W32SetTimer
BeginDeferWindowPos  4  W32BeginDeferWindowPos
DeferWindowPos      32  W32DeferWindowPos
EndDeferWindowPos    4  W32EndDeferWindowPos
SystemParametersInfoA 16 W32SystemParametersInfoA
WinHelpA            16  W32WinHelpA
SetWindowsHookExA   16  W32SetWindowsHookExA
UnhookWindowsHookEx  4  W32UnhookWindowsHookEx
CallNextHookEx      16  W32CallNextHookEx
CharLowerA           4  W32CharLowerA
CharToOemA           8  W32CharToOemA
OemToCharA           8  W32OemToCharA
CharToOemBuffA      12  W32CharToOemBuffA
wsprintfA            0  W32wsprintfA
wvsprintfA          12  W32wvsprintfA
LoadStringA         16  W32LoadStringA
LoadBitmapA          8  W32LoadBitmapA
LoadMenuA            8  W32LoadMenuA
LoadAcceleratorsA    8  W32LoadAcceleratorsA
DialogBoxParamA     20  W32DialogBoxParamA
CreateDialogParamA  20  W32CreateDialogParamA
SetClipboardData     8  W32SetClipboardData
GetClipboardData     4  W32GetClipboardData

# ---- Photoshop's plug-ins, stage 5
GetDlgItemInt       16  W32GetDlgItemInt
MapWindowPoints     16  W32MapWindowPoints
SetForegroundWindow  4  W32SetForegroundWindow
MoveWindow          24  =MoveWindow
