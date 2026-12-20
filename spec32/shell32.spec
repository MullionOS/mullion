# shell32.spec - Win32 SHELL32 over the Win16 SHELL, Win32s stage 3. See
# user32.spec for the format.
module SHELL32

DragAcceptFiles      8  =W16DragAcceptFiles/v
DragFinish           4  =W16DragFinish/v
DragQueryFileA      16  W32DragQueryFileA
