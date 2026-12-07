# gdi.spec - the GDI entry points this kernel already implements.
#
# Everything here was written in milestone 4 for our own shell and has
# never been reachable from 16-bit code. Exposing it is a line each,
# which is decision 6 paying off: the thunk, the retf size and the
# dispatch entry are all generated from this file.
#
# THE ORDINALS ARE WINDOWS' OWN, read out of the vendor's import library
# by tools/mkwin16names.py and not chosen here. An IMPORTORDINAL fixup
# says GDI.@34 and nothing else, so an ordinal invented for our
# convenience would send a 1993 binary to a function of the same shape
# and the wrong meaning - a failure with no connection to its cause.
#
# Columns are as spec/win311.spec documents them. The argument types
# that matter here:
#
#   w  WORD, 2 bytes           a handle, a flag
#   i  int,  2 bytes SIGNED    a coordinate, widened to our 32-bit int
#   d  DWORD, 4 bytes          a COLORREF, a raster op
#   p  far pointer, 4 bytes    selector:offset, converted by the handler
#
# `i` rather than `w` for every coordinate is not fussiness. A window
# dragged off the left of the screen has a negative x, and reading that
# as unsigned puts it at 65535 instead - which draws nothing, refuses no
# call, and looks like a clipping bug.

# ---- attributes ----------------------------------------------------
1   SETBKCOLOR    wd     dword  SetBkColor
2   SETBKMODE     wi     int    SetBkMode
9   SETTEXTCOLOR  wd     dword  SetTextColor

# ---- drawing -------------------------------------------------------
19  LINETO        wii    int    LineTo
20  MOVETO        wii    dword  MoveTo
27  RECTANGLE     wiiii  int    Rectangle
29  PATBLT        wiiiid int    PatBlt
34  BITBLT        wiiiiwiid int BitBlt

# ---- objects -------------------------------------------------------
45  SELECTOBJECT  ww     word   SelectObject
52  CREATECOMPATIBLEDC w word   CreateCompatibleDC
61  CREATEPEN     iid    word   CreatePen
66  CREATESOLIDBRUSH d   word   CreateSolidBrush
68  DELETEDC      w      int    DeleteDC
69  DELETEOBJECT  w      int    DeleteObject
87  GETSTOCKOBJECT i     word   GetStockObject

# ---- text ----------------------------------------------------------
#
# GetTextExtent takes a far pointer to the string, so it is the one
# entry here that cannot name the native function directly: the handler
# in win16gdi.c turns selector:offset into something the kernel can
# read and calls GetTextExtent itself.
91  GETTEXTEXTENT wpi    dword  W16GetTextExtent

# ---- the rest of what already exists -------------------------------
#
# Added once the survey made the point that CLOCK's 43 were not all of
# them: 77 of the 667 entry points the shipped desktop wants are already
# native here, and the difference between 43 and 77 is one spec line
# each. An entry point every application shares costs nothing extra to
# expose and stops being a gap for all of them at once.
13  SETVIEWPORTORG  wii   dword  SetViewportOrg
22  INTERSECTCLIPRECT wiiii int  IntersectClipRect
31  SETPIXEL        wiid  dword  SetPixel
33  TEXTOUT         wiipi int    W16TextOut
51  CREATECOMPATIBLEBITMAP wii word W16CreateCompatibleBitmap
58  CREATEHATCHBRUSH id   word   CreateHatchBrush
60  CREATEPATTERNBRUSH w  word   CreatePatternBrush
77  GETCLIPBOX      wp    int    W16GetClipBox
83  GETPIXEL        wii   dword  GetPixel

# ---- the rest of CLOCK's list, milestone 16.6 ------------------------
4   SETROP2         wi    int    W16SetROP2
57  CREATEFONTINDIRECT p  word   W16CreateFontIndirect
80  GETDEVICECAPS   wi    int    W16GetDeviceCaps
128 MULDIV          iii   int    W16MulDiv
154 GETNEARESTCOLOR wd    dword  W16GetNearestColor
156 CREATEDISCARDABLEBITMAP wii word W16CreateDiscardableBitmap
346 SETTEXTALIGN    ww    word   W16SetTextAlign
351 EXTTEXTOUT      wiiwppip int W16ExtTextOut

# ---- the rest of CALC's list, milestone 16.10 ------------------------
#
# GetTextMetrics is the one an application LAYS ITSELF OUT against, so a
# wrong number there does not look wrong - it puts a program's contents
# in the wrong place. See shape.c; every value comes from font.c.
28  ROUNDRECT       wiiiiii int  RoundRect
93  GETTEXTMETRICS  wp    bool   W16GetTextMetrics

# ---- the DIB reader, milestone 16.14 ---------------------------------
#
# Two entry points and a file of arithmetic behind them. The argument
# list of SetDIBitsToDevice is twelve items and twenty-eight bytes, which
# was checked against WINMINE's own call site rather than counted off a
# declaration: it pushes fourteen words before the far call.
442 CREATEDIBITMAP    wpdppw        word  W16CreateDIBitmap
443 SETDIBITSTODEVICE wiiwwiiwwppw  int   W16SetDIBitsToDevice

# ---- what SOL.EXE and the rest were waiting on, milestone 16.15 --------
#
# GetObject is wanted by thirteen of the twenty-four, StretchBlt by nine,
# SaveDC and RestoreDC by seven each. LineDDA is wanted by one - SOL -
# and is here anyway because it is the only entry point in GDI that calls
# the PROGRAM back, and a deck of cards sliding across a table is what it
# was for.
30  SAVEDC          w     int    SaveDC
35  STRETCHBLT      wiiiiwiiiid int StretchBlt
39  RESTOREDC       wi    bool   RestoreDC
79  GETDCORG        w     dword  GetDCOrg
82  GETOBJECT       wip   int    W16GetObject
100 LINEDDA         iiiidd int   W16LineDDA
103 PTVISIBLE       wii   bool   PtVisible
104 RECTVISIBLE     wp    bool   W16RectVisible
148 SETBRUSHORG     wii   dword  SetBrushOrg
150 UNREALIZEOBJECT w     bool   UnrealizeObject

# ---- the three CHARMAP was waiting on, milestone 16.15 -----------------
#
# CHARMAP.EXE is a program about nothing but fonts, so these three are
# the whole of what stood between it and running - and they are one
# subject rather than three errands: what faces are there, how wide is
# each character in one, and give me that face.
#
# CreateFont's fourteen arguments are five ints, eight BYTEs that PASCAL
# pushes as a word apiece, and a far pointer: thirty bytes. Counted from
# the vendor's own declaration rather than from the manual's prose.
56  CREATEFONT      iiiiiwwwwwwwwp word W16CreateFont
330 ENUMFONTFAMILIES wppd  int    W16EnumFontFamilies
350 GETCHARWIDTH    wwwp  bool   W16GetCharWidth

# ---- milestone 16.17 --------------------------------------------------

# An information context: a DC to ask rather than to draw on. There is
# one device here and it is the screen, so this is a screen DC - see
# win16gdi.c for why that is the honest answer rather than zero.
153 CREATEIC        pppp  word   W16CreateIC

# ---- milestone 16.18: the mapping modes -------------------------------
#
# Nine of the twenty-four set a window extent, which made SetWindowExt
# the most-wanted missing GDI entry point. All of these take scalars
# except the two conversions, so the spec line IS the implementation for
# seven of the nine - decision 6 again.
#
3   SETMAPMODE      wi    int    SetMapMode
81  GETMAPMODE      w     int    GetMapMode
11  SETWINDOWORG    wii   dword  SetWindowOrg
12  SETWINDOWEXT    wii   dword  SetWindowExt
14  SETVIEWPORTEXT  wii   dword  SetViewportExt
94  GETVIEWPORTEXT  w     dword  GetViewportExt
95  GETVIEWPORTORG  w     dword  GetViewportOrg
96  GETWINDOWEXT    w     dword  GetWindowExt
97  GETWINDOWORG    w     dword  GetWindowOrg
99  LPTODP          wpi   bool   W16LPtoDP
67  DPTOLP          wpi   bool   W16DPtoLP

# The device, and the one there is not. CreateDC on "DISPLAY" is a
# screen DC; on a printer it is zero, which is what a program of the era
# saw when no printer was attached and what every one of them checked
# for. Escape is the printer and is refused - printing is a non-goal,
# and a refusal is "you cannot print" where an absence is "the program
# does not start". See win16gdi.c.
53  CREATEDC        pppp  word   W16CreateDC
38  ESCAPE          wiipp int    W16Escape

# A bitmap from the caller's own bits, which is what
# CreateCompatibleBitmap is not. Eight of the twenty-four want it.
48  CREATEBITMAP    iiwwp word   W16CreateBitmap

# ---- milestone 16.22: regions -----------------------------------------
#
# Eight of the twenty-four want a region and could not have one, which
# is what finally paid for the band list milestone 4 deferred. The set
# operations are in region.c and know nothing about handles; this is the
# GDI object over them.
#
# Every one that takes a POINT or a RECT needs a handler, because a
# Win16 caller passes selector:offset - and CreatePolygonRgn needs one
# for a second reason: an array of POINTs has to be reachable as an
# array, which is what makes it a copy rather than a cast.
#
64  CREATERECTRGN        iiii  word  CreateRectRgn
65  CREATERECTRGNINDIRECT p     word  W16CreateRectRgnIndirect
63  CREATEPOLYGONRGN     pii   word  W16CreatePolygonRgn
172 SETRECTRGN           wiiii bool  SetRectRgn
47  COMBINERGN           wwwi  int   CombineRgn
101 OFFSETRGN            wii   int   OffsetRgn
161 PTINREGION           wii   bool  PtInRegion
181 RECTINREGION         wp    bool  W16RectInRegion
72  EQUALRGN             ww    bool  EqualRgn
134 GETRGNBOX            wp    int   W16GetRgnBox

40  FILLRGN              www   bool  FillRgn
41  FRAMERGN             wwwii bool  FrameRgn
42  INVERTRGN            ww    bool  InvertRgn
43  PAINTRGN             ww    bool  PaintRgn

# The clip. SelectClipRgn with a null region takes the narrowing away,
# which is how every caller puts it back.
44  SELECTCLIPRGN        ww    int   SelectClipRgn
21  EXCLUDECLIPRECT      wiiii int   ExcludeClipRect
32  OFFSETCLIPRGN        wii   int   OffsetClipRgn

# Polygons, which share the region's scan conversion rather than having
# one of their own - so there is one fill rule in this kernel.
36  POLYGON              wpi   bool  W16Polygon
37  POLYLINE             wpi   bool  W16Polyline
6   SETPOLYFILLMODE      wi    int   SetPolyFillMode
84  GETPOLYFILLMODE      w     int   GetPolyFillMode

78  GETCURRENTPOSITION   w     dword GetCurrentPosition

# The pair that moves pixels between a DIB and a bitmap, wanted by three
# of the twenty-four. uStartScan is counted from the BOTTOM; see dib.c.
440 SETDIBITS   wwwwppw int  W16SetDIBits
441 GETDIBITS   wwwwppw int  W16GetDIBits

# The colour a program asked for, which it needs in order to put it
# back. REGEDIT reads it to draw its tree in the system colours.
90  GETTEXTCOLOR         w     dword GetTextColor

# ---- metafiles, milestone 16.25 ---------------------------------------
#
# Nine entry points and one subsystem, wanted by seven of the twenty-four
# - the top of the grouped list after 16.23. What they are FOR is one
# thing rather than nine: a metafile is how a picture moved between
# programs in 1993, so three of these record one and four play one back.
#
# CreateMetaFile answers with an HDC rather than a metafile, which is
# the part of the interface worth noticing: the recorder IS a device
# context, and everything a program already knows about drawing works
# on it unchanged.
125 CREATEMETAFILE       p     word  W16CreateMetaFile
126 CLOSEMETAFILE        w     word  CloseMetaFile
123 PLAYMETAFILE         ww    bool  PlayMetaFile
127 DELETEMETAFILE       w     bool  DeleteMetaFile
124 GETMETAFILE          p     word  W16GetMetaFile
151 COPYMETAFILE         wp    word  W16CopyMetaFile

# The two that hand the bits over, which is what makes the clipboard's
# CF_METAFILEPICT reachable: a program that took a picture off the
# clipboard has a global block rather than a metafile.
160 SETMETAFILEBITS      w     word  W16SetMetaFileBits
159 GETMETAFILEBITS      w     word  W16GetMetaFileBits

# And walking one a record at a time, which is what CLIPBRD and PRINTMAN
# do rather than playing the whole thing.
175 ENUMMETAFILE         wwpd  bool  W16EnumMetaFile
176 PLAYMETAFILERECORD   wppw  void  W16PlayMetaFileRecord

# ---- the rest of 16.25's GDI list --------------------------------------
#
# SetStretchBltMode is remembered and cannot be honoured - the blitter
# samples nearest neighbour, which IS STRETCH_DELETESCANS - and it is
# wanted by five of the twenty-four and by every metafile that carries a
# picture. See dc.c.
7   SETSTRETCHBLTMODE    wi    int   SetStretchBltMode
88  GETSTRETCHBLTMODE    w     int   GetStretchBltMode

# An ellipse is a rounded rectangle whose corner is the whole rectangle,
# so there is one ellipse rasteriser here rather than two that
# eventually disagree about a pixel. See shape.c.
24  ELLIPSE              wiiii int   Ellipse

# The two getters WINHELP wanted, both of which were already written and
# had never been named in a spec file - which is 16.13's finding in
# miniature and the reason that milestone exists.
75  GETBKCOLOR           w     dword GetBkColor
345 GETTEXTALIGN         w     word  GetTextAlign

# A DIB onto the device with a stretch, which 16.14 left out because
# nothing on the desktop imported it. What wanted it turned out not to
# be a program but a RECORD inside a metafile.
439 STRETCHDIBITS        wiiiiiiiippwd int W16StretchDIBits

# Palettes. There is no hardware table to realize one into, so what
# these do is remember and answer - see gdiobj.c, where the reason that
# is the TRUE answer rather than a convenient one is written out.
360 CREATEPALETTE        p     word  W16CreatePalette
363 GETPALETTEENTRIES    wwwp  word  W16GetPaletteEntries
364 SETPALETTEENTRIES    wwwp  word  W16SetPaletteEntries
375 GETSYSTEMPALETTEENTRIES wwwp word W16GetSystemPaletteEntries
370 GETNEARESTPALETTEINDEX  wd  word  GetNearestPaletteIndex

# The two font questions TERMINAL asks, milestone 16.26. EnumFonts is
# EnumFontFamilies with its second argument meaning a FACE rather than
# a family, which with one face at one size has nothing to bite on;
# GetTextFace answers a length that EXCLUDES the terminator, which is
# the opposite sense from RegQueryValue four entry points away.
70  ENUMFONTS     wppd  int   W16EnumFonts
92  GETTEXTFACE   wip   int   W16GetTextFace

# ---- the bitmap's bits, milestone 16.33 -----------------------------
#
# Get and SetBitmapBits are what make a DEVICE-DEPENDENT bitmap's pixels
# reachable from a program, and the D is the whole of what they promise:
# the bytes are this device's format, which GetObject already declares
# as bmWidthBytes = w * 4 and bmBitsPixel = 32. A program that wants a
# format it can reason about asks for a DIB.
#
# The count is a LONG on both sides, which is why `l` appears here for
# the first time in this file: a bitmap can be larger than a word even
# when the one PBRUSH.DLL asks about is not.
#
# ExtFloodFill is the paint bucket, and its last argument decides
# whether the colour is the fence or the paint - see shape.c.
74  GETBITMAPBITS       wld   long   W16GetBitmapBits
106 SETBITMAPBITS       wld   long   W16SetBitmapBits
163 SETBITMAPDIMENSION  wii   dword  W16SetBitmapDimension
162 GETBITMAPDIMENSION  w     dword  W16GetBitmapDimension
149 GETBRUSHORG         w     dword  W16GetBrushOrg
85  GETROP2             w     int    GetROP2
366 UPDATECOLORS        w     int    W16UpdateColors
307 GETCHARABCWIDTHS    wwwp  int    W16GetCharABCWidths
372 EXTFLOODFILL        wiidw int    ExtFloodFill
71  ENUMOBJECTS         wipd  int    W16EnumObjects

# ---- milestone 16.36: the two GDI singles WRITE.EXE was waiting on -----
#
# **SetTextJustification IS HOW A LINE IS JUSTIFIED**, and it is the one
# entry point here whose value is in the AGREEMENT between two others: a
# TextOut that honours it and a GetTextExtent that does not hands a word
# processor a layout its own arithmetic disagrees with, silently. See
# just_width in shape.c, which is the one place the rule lives and which
# both of them read.
#
# WRITE is the only binary in the 245 that imports it, which is what the
# tail of "What a whole desktop wants" looks like from the far end.
10  SETTEXTJUSTIFICATION wii   int   SetTextJustification

# And CreateBitmapIndirect, which is CreateBitmap with its five
# arguments read out of a fourteen-byte BITMAP the caller supplies. It
# calls the same handler rather than having a second conversion, because
# two of them is how the one nobody exercises drifts. Five binaries want
# it - CLIPBRD, CLIPSRV, NETDDE, SCHDPLUS and WRITE.
49  CREATEBITMAPINDIRECT p     word  W16CreateBitmapIndirect

# ---- Office 4.2's setup ----------------------------------------------
#
# Its own TrueType faces, which its billboards draw in: a .FOT made
# for one, the face added, drawn as itself and removed - see tfont.c and
# win16gdi.c.
119 ADDFONTRESOURCE            p     int   W16AddFontResource
136 REMOVEFONTRESOURCE         p     bool  W16RemoveFontResource
310 CREATESCALABLEFONTRESOURCE wppp  bool  W16CreateScalableFontResource

# ---- the Ex forms, for Office 4.2 ----------------------------------
#
# 3.1's spelling of the 3.0 calls that packed a point into a DWORD: the
# point goes through a pointer and the answer is TRUE. Word 6 and OLE 2
# import them; each is the old function and a store - see win16gdi.c.
468 GETBITMAPDIMENSIONEX wp      word  W16GetBitmapDimensionEx
469 GETBRUSHORGEX        wp      word  W16GetBrushOrgEx
470 GETCURRENTPOSITIONEX wp      word  W16GetCurrentPositionEx
471 GETTEXTEXTENTPOINT   wpip    word  W16GetTextExtentPoint
472 GETVIEWPORTEXTEX     wp      word  W16GetViewportExtEx
473 GETVIEWPORTORGEX     wp      word  W16GetViewportOrgEx
474 GETWINDOWEXTEX       wp      word  W16GetWindowExtEx
475 GETWINDOWORGEX       wp      word  W16GetWindowOrgEx
476 OFFSETVIEWPORTORGEX  wiip    word  W16OffsetViewportOrgEx
477 OFFSETWINDOWORGEX    wiip    word  W16OffsetWindowOrgEx
478 SETBITMAPDIMENSIONEX wiip    word  W16SetBitmapDimensionEx
479 SETVIEWPORTEXTEX     wiip    word  W16SetViewportExtEx
480 SETVIEWPORTORGEX     wiip    word  W16SetViewportOrgEx
481 SETWINDOWEXTEX       wiip    word  W16SetWindowExtEx
482 SETWINDOWORGEX       wiip    word  W16SetWindowOrgEx
483 MOVETOEX             wiip    word  W16MoveToEx
484 SCALEVIEWPORTEXTEX   wiiiip  word  W16ScaleViewportExtEx
485 SCALEWINDOWEXTEX     wiiiip  word  W16ScaleWindowExtEx
196 SETMETAFILEBITSBETTER w      word  W16SetMetaFileBits

# ---- the rest of Word 6's own ---------------------------------------
76  GETBKMODE            w          word  W16GetBkMode
17  OFFSETVIEWPORTORG    wii        dword W16OffsetViewportOrg
62  CREATEPENINDIRECT    p          word  W16CreatePenIndirect
23  ARC                  wiiiiiiii  bool  W16Arc
26  PIE                  wiiiiiiii  bool  W16Pie
348 CHORD                wiiiiiiii  bool  W16Chord
332 GETKERNINGPAIRS      wip        int   W16GetKerningPairs
308 GETOUTLINETEXTMETRICS wwp       word  W16GetOutlineTextMetrics
309 GETGLYPHOUTLINE      wwwpdpp    dword W16GetGlyphOutline
376 RESETDC              wp         word  W16ResetDC
377 STARTDOC             wp         int   W16StartDoc
378 ENDDOC               w          int   W16EndDoc
379 STARTPAGE            w          int   W16StartPage
380 ENDPAGE              w          int   W16EndPage
381 SETABORTPROC         wp         int   W16SetAbortProc
382 ABORTDOC             w          int   W16AbortDoc

# ---- for Excel 5 ----------------------------------------------------
18  SCALEVIEWPORTEXT     wiiii      dword W16ScaleViewportExt
16  SCALEWINDOWEXT       wiiii      dword W16ScaleWindowExt
349 SETMAPPERFLAGS       wd         dword W16SetMapperFlags
54  CREATEELLIPTICRGN    iiii       word  W16CreateEllipticRgn
55  CREATEELLIPTICRGNINDIRECT p     word  W16CreateEllipticRgnIndirect
444 CREATEROUNDRECTRGN   iiiiii     word  W16CreateRoundRectRgn
50  CREATEBRUSHINDIRECT  p          word  W16CreateBrushIndirect
445 CREATEDIBPATTERNBRUSH ww        word  W16CreateDIBPatternBrush

# ---- for PowerPoint 4 -----------------------------------------------
313 GETRASTERIZERCAPS    pw         bool  W16GetRasterizerCaps
368 RESIZEPALETTE        ww         bool  W16ResizePalette
367 ANIMATEPALETTE       wwwp       void  W16AnimatePalette
15  OFFSETWINDOWORG      wii        dword W16OffsetWindowOrg
311 GETFONTDATA          wddpd      dword W16GetFontData

# ---- the real Print Manager, run as an instrument ---------------------
# GDI's own spool queue, which nothing here keeps: no job is ever waiting.
245 GETSPOOLJOB          wd         dword W16GetSpoolJob
