# gdi32.spec - Win32 GDI32 entry points over the Win16 GDI, Win32s stage
# 3, in w32user.c. See user32.spec for the format.
module GDI32

TextOutA          20  W32TextOutA
GetStockObject     4  W32GetStockObject
SelectObject       8  W32SelectObject
DeleteObject       4  W32DeleteObject
SetBkMode          8  W32SetBkMode
SetTextColor       8  W32SetTextColor
CreateSolidBrush   4  W32CreateSolidBrush
Rectangle         20  W32Rectangle
GetPixel          12  W32GetPixel
