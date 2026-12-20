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

# ---- the native function of the same name, its arguments as they are
BitBlt              36  =BitBlt
CombineRgn          16  =CombineRgn
CreateCompatibleBitmap 12 =CreateCompatibleBitmap
CreateCompatibleDC   4  =CreateCompatibleDC
CreatePatternBrush   4  =CreatePatternBrush
CreatePen           12  =CreatePen
CreateRectRgn       16  =CreateRectRgn
DeleteDC             4  =DeleteDC
FillRgn             12  =FillRgn
FrameRgn            20  =FrameRgn
GetBkMode            4  =GetBkMode
GetNearestPaletteIndex 8 =GetNearestPaletteIndex
GetTextColor         4  =GetTextColor
InvertRgn            8  =InvertRgn
LineTo              12  =LineTo
OffsetRgn           12  =OffsetRgn
PatBlt              24  =PatBlt
PlayMetaFile         8  =PlayMetaFile
PtInRegion          12  =PtInRegion
RealizePalette       4  =RealizePalette
RoundRect           28  =RoundRect
SelectClipRgn        8  =SelectClipRgn
SelectPalette       12  =SelectPalette
SetBkColor           8  =SetBkColor
SetMapMode           8  =SetMapMode
SetROP2              8  =SetROP2
SetRectRgn          20  =SetRectRgn
StretchBlt          44  =StretchBlt
UnrealizeObject      4  =UnrealizeObject
SetPixel            16  =SetPixel
GetDeviceCaps        8  =W16GetDeviceCaps

# ---- written by hand, in w32gdi.c
CreateFontIndirectA  4  W32CreateFontIndirectA
CreateFontA         56  W32CreateFontA
GetTextMetricsA      8  W32GetTextMetricsA
GetTextExtentPointA 16  W32GetTextExtentPointA
ExtTextOutA         32  W32ExtTextOutA
AddFontResourceA     4  W32AddFontResourceA
RemoveFontResourceA  4  W32RemoveFontResourceA
EnumFontsA          16  W32EnumFontsA
EnumFontFamiliesA   16  W32EnumFontsA
GetKerningPairsA    12  W32GetKerningPairsA
GetFontData         20  W32GetFontData
GetObjectA          12  W32GetObjectA
CreateBrushIndirect  4  W32CreateBrushIndirect
CreateBitmap        20  W32CreateBitmap
CreateBitmapIndirect 4  W32CreateBitmapIndirect
CreateDiscardableBitmap 12 W32CreateDiscardableBitmap
GetBitmapBits       12  W32GetBitmapBits
SetBitmapBits       12  W32SetBitmapBits
StretchDIBits       52  W32StretchDIBits
SetDIBits           28  W32SetDIBits
GetDIBits           28  W32GetDIBits
CreateDIBitmap      24  W32CreateDIBitmap
CreateDIBPatternBrush 8 W32CreateDIBPatternBrush
CreateDIBPatternBrushPt 8 W32CreateDIBPatternBrushPt
CreatePalette        4  W32CreatePalette
GetPaletteEntries   16  W32GetPaletteEntries
GetSystemPaletteEntries 16 W32GetSystemPaletteEntries
SetSystemPaletteUse  8  W32SetSystemPaletteUse
GetRgnBox            8  W32GetRgnBox
CreateEllipticRgnIndirect 4 W32CreateEllipticRgnIndirect
CreatePolygonRgn    12  W32CreatePolygonRgn
LPtoDP              12  W32LPtoDP
MoveToEx            16  W32MoveToEx
SetWindowOrgEx      16  W32SetWindowOrgEx
SetWindowExtEx      16  W32SetWindowExtEx
SetViewportExtEx    16  W32SetViewportExtEx
SetBrushOrgEx       16  W32SetBrushOrgEx
GetWindowOrgEx       8  W32GetWindowOrgEx
CreateDCA           16  W32CreateDCA
CreateICA           16  W32CreateICA
Escape              20  W32Escape
StartDocA            8  W32StartDocA
StartPage            4  W32StartPage
EndPage              4  W32EndPage
EndDoc               4  W32EndDoc
AbortDoc             4  W32AbortDoc
SetAbortProc         8  W32SetAbortProc

# ---- Photoshop's plug-ins, stage 5
GetCharWidthA       16  W32GetCharWidthA
GetSystemPaletteUse  4  W32GetSystemPaletteUse
Ellipse             20  =Ellipse
SetStretchBltMode    8  =SetStretchBltMode
SetTextAlign         8  =SetTextAlign
