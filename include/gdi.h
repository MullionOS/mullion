#ifndef GDI_H
#define GDI_H

#include "types.h"

/*
 * **THE DISPLAY THIS SYSTEM SAYS IT IS: 65,536 COLOURS.** Decided by
 * the person whose project this is, in November 2026: a 1993 machine
 * with a good card - an S3 805, a Mach32, a Cirrus 542x - ran Windows
 * 3.1 at 16 bits per pixel, and a program reads this to choose its
 * artwork. It was the 16-colour SuperVGA until then.
 *
 * It is what programs are TOLD. The surface is 32 bits and drawing stays
 * exact; what reaches the PANEL is rounded to 5-6-5, as such a card's
 * DAC showed it - asked for in November 2026, see fb_present. So the
 * measured palette is what programs draw with and read back, and the
 * screen shows it as a 65K card did. GetDeviceCaps and the icon chooser
 * both read this.
 */
#define DISPLAY_BITS    16

/*
 * GDI, in the shape the SDK describes it, so that the thunks in milestone 6
 * can hand arguments straight through rather than translating between two
 * different ideas of what a brush is.
 *
 * Clipping is a single rectangle per DC. CLAUDE.md says to promote that to
 * a y-sorted band list only when overlapping windows force it, and nothing
 * overlaps yet.
 */

typedef HANDLE16 HGDIOBJ;
typedef HANDLE16 HDC;
typedef HANDLE16 HPEN;
typedef HANDLE16 HBRUSH;
typedef HANDLE16 HFONT;
typedef HANDLE16 HBITMAP;
typedef HANDLE16 HRGN;
typedef HANDLE16 HWND;

/*
 * COLORREF is 0x00bbggrr: red in the LOW byte, which is how the SDK's RGB
 * macro builds it. The framebuffer wants 0x00rrggbb. They are not the same
 * number and the swap happens once, at the device edge, in dc.c.
 */
#define RGB(r, g, b)  ((COLORREF)((uint8_t)(r) \
                       | ((uint32_t)(uint8_t)(g) << 8) \
                       | ((uint32_t)(uint8_t)(b) << 16)))
#define GetRValue(c)  ((uint8_t)((c) & 0xFF))
#define GetGValue(c)  ((uint8_t)(((c) >> 8) & 0xFF))
#define GetBValue(c)  ((uint8_t)(((c) >> 16) & 0xFF))

/* Pen styles. */
#define PS_SOLID        0
#define PS_DASH         1
#define PS_DOT          2
#define PS_DASHDOT      3
#define PS_DASHDOTDOT   4
#define PS_NULL         5

/* A pen whose whole width falls INSIDE the shape it outlines, rather
   than half of it either side of the boundary. It is a style this
   kernel's one-pixel pen cannot draw differently, and it exists because
   EnumObjects has to report the styles a device has. */
#define PS_INSIDEFRAME  6

/* Brush styles, as BS_ in the SDK. */
#define BS_SOLID        0
#define BS_NULL         1
#define BS_HOLLOW       BS_NULL      /* the SDK's two names for one style */
#define BS_HATCHED      2
#define BS_PATTERN      3

/* Hatch styles. */
#define HS_HORIZONTAL   0
#define HS_VERTICAL     1
#define HS_FDIAGONAL    2
#define HS_BDIAGONAL    3
#define HS_CROSS        4
#define HS_DIAGCROSS    5

/* Background modes. */
#define TRANSPARENT     1
#define OPAQUE          2

/* Stock objects, with the SDK's indices. */
#define WHITE_BRUSH     0
#define LTGRAY_BRUSH    1
#define GRAY_BRUSH      2
#define DKGRAY_BRUSH    3
#define BLACK_BRUSH     4
#define NULL_BRUSH      5
#define HOLLOW_BRUSH    NULL_BRUSH
#define WHITE_PEN       6
#define BLACK_PEN       7
#define NULL_PEN        8
#define OEM_FIXED_FONT  10
#define ANSI_FIXED_FONT 11
#define ANSI_VAR_FONT   12
#define SYSTEM_FONT     13
#define DEVICE_DEFAULT_FONT 14
#define DEFAULT_PALETTE 15
#define SYSTEM_FIXED_FONT 16

/*
 * Binary raster operations, with the SDK's numbering. R2_COPYPEN is the
 * default and is what a DC starts with; R2_NOT and R2_XORPEN are the two
 * that matter, being how a program draws something it means to rub out
 * again. See dc_plot.
 */
#define R2_BLACK         1
#define R2_NOTMERGEPEN   2
#define R2_MASKNOTPEN    3
#define R2_NOTCOPYPEN    4
#define R2_MASKPENNOT    5
#define R2_NOT           6
#define R2_XORPEN        7
#define R2_NOTMASKPEN    8
#define R2_MASKPEN       9
#define R2_NOTXORPEN    10
#define R2_NOP          11
#define R2_MERGENOTPEN  12
#define R2_COPYPEN      13
#define R2_MERGEPENNOT  14
#define R2_MERGEPEN     15
#define R2_WHITE        16

/*
 * Text alignment. The horizontal choice is a THREE-VALUE field masked by
 * TA_CENTER rather than two independent bits, which is why TA_CENTER is
 * 6 and not 4: it is TA_RIGHT plus a bit.
 */
#define TA_NOUPDATECP    0
#define TA_UPDATECP      1
#define TA_LEFT          0
#define TA_RIGHT         2
#define TA_CENTER        6
#define TA_TOP           0
#define TA_BOTTOM        8
#define TA_BASELINE     24

int  SetROP2(HDC hdc, int mode);
int  GetROP2(HDC hdc);
UINT SetTextAlign(HDC hdc, UINT flags);
UINT GetTextAlign(HDC hdc);

/*
 * **THE FIFTEEN NAMED TERNARY RASTER OPERATIONS.** Milestone 4 handled
 * seven of them as special cases and refused the rest; 16.15 replaced that
 * with the real engine, because **the middle byte of a ROP code IS its
 * truth table** over pattern, source and destination - see blt.c. So
 * these names are now documentation rather than a list of what works:
 * any of the 256 ternary operations is honoured, named or not.
 *
 * The four SOL.EXE needed are SRCAND and SRCPAINT, which is how every
 * program of the era drew a transparent bitmap - AND the mask down,
 * then OR the picture into the hole it left.
 */
#define SRCCOPY         0x00CC0020ul    /* S            */
#define SRCPAINT        0x00EE0086ul    /* S | D        */
#define SRCAND          0x008800C6ul    /* S & D        */
#define SRCINVERT       0x00660046ul    /* S ^ D        */
#define SRCERASE        0x00440328ul    /* S & ~D       */
#define NOTSRCCOPY      0x00330008ul    /* ~S           */
#define NOTSRCERASE     0x001100A6ul    /* ~(S | D)     */
#define MERGECOPY       0x00C000CAul    /* S & P        */
#define MERGEPAINT      0x00BB0226ul    /* ~S | D       */
#define PATCOPY         0x00F00021ul    /* P            */
#define PATPAINT        0x00FB0A09ul    /* P | ~S | D   */
#define PATINVERT       0x005A0049ul    /* P ^ D        */
#define DSTINVERT       0x00550009ul    /* ~D           */
#define BLACKNESS       0x00000042ul    /* 0            */
#define WHITENESS       0x00FF0062ul    /* 1            */

void gdi_init(void);

/* Device contexts. GetDC draws on a cache of five, the way 3.x did, so an
   application that leaks them starts failing after five. */
HDC      GetDC(HWND hwnd);
void     dc_window_moved(HWND hwnd, int dx, int dy);   /* an own DC follows */
extern unsigned g_win_gen;  /* bumped on any show, hide, move or destroy */
int      ReleaseDC(HWND hwnd, HDC hdc);
HDC      CreateCompatibleDC(HDC hdc);
int      DeleteDC(HDC hdc);

/* Objects. */
HBITMAP  CreateCompatibleBitmap(HDC hdc, int w, int h);

/* ---- milestone 16.15 ----------------------------------------------- */

/* BitBlt with two sizes; nearest neighbour, and a negative extent
   mirrors. See blt.c. */
int      StretchBlt(HDC hdcDst, int x, int y, int w, int h,
                    HDC hdcSrc, int sx, int sy, int sw, int sh, DWORD rop);

DWORD    GetDCOrg(HDC hdc);
BOOL     PtVisible(HDC hdc, int x, int y);
BOOL     RectVisible(HDC hdc, const RECT *r);
DWORD    SetBrushOrg(HDC hdc, int x, int y);
DWORD    GetBrushOrg(HDC hdc);

/* The high-water mark of the DC table, so its size stays a measurement. */
void     dc_report(void);

/* A cached DC belongs to whoever took it, and a task that ends
   without releasing one gives it back - the ninth sweep, beside
   the icons, the atoms and the metafiles. See dc_task_ended. */
void     dc_task_ended(int task);

/* The paint bucket, checked by AREA: where a fill stops is the whole of
   what it does, and one that stops in the wrong place still draws. */
void     flood_selftest(void);

/*
 * **THE TWO FILL TYPES ARE OPPOSITE QUESTIONS ABOUT THE SAME COLOUR.**
 * BORDER fills while the pixel is NOT `cr`, so `cr` is the fence;
 * SURFACE fills while it IS `cr`, so `cr` is the paint being replaced.
 */
#define FLOODFILLBORDER   0
#define FLOODFILLSURFACE  1

/* The paint bucket. `type` is FLOODFILLBORDER or FLOODFILLSURFACE, and
   which one decides whether `cr` is the colour to STOP at or the colour
   to replace - see shape.c. */
int      ExtFloodFill(HDC hdc, int x, int y, COLORREF cr, WORD type);
BOOL     UnrealizeObject(HGDIOBJ obj);
int      SaveDC(HDC hdc);
BOOL     RestoreDC(HDC hdc, int level);
HPEN     CreatePen(int style, int width, COLORREF color);
HBRUSH   CreateSolidBrush(COLORREF color);
HBRUSH   CreateHatchBrush(int style, COLORREF color);

/*
 * A brush that tiles a bitmap. 8x8 is what the original expected and what
 * everything here uses; the drag outline a window shows while it is being
 * moved is a 50% pattern inverted onto the screen, and that is what this
 * exists for.
 */
HBRUSH   CreatePatternBrush(HBITMAP bm);
HGDIOBJ  GetStockObject(int index);
void     dc_set_device_origin(HDC hdc, int x, int y);
HGDIOBJ  SelectObject(HDC hdc, HGDIOBJ obj);
int      DeleteObject(HGDIOBJ obj);

/* DC attributes. */
COLORREF SetTextColor(HDC hdc, COLORREF c);
COLORREF SetBkColor(HDC hdc, COLORREF c);
COLORREF GetBkColor(HDC hdc);
COLORREF GetTextColor(HDC hdc);
int      SetBkMode(HDC hdc, int mode);
int      GetBkMode(HDC hdc);

/*
 * **THE MAPPING MODES**, milestone 16.18, and the numbers are the SDK's.
 *
 * Nine of the twenty-four shipped applications use them and all nine
 * set a window extent, which is why SetWindowExt was the most-wanted
 * missing GDI entry point. What they set was measured rather than
 * assumed, by reading the constant off the call site: WRITE.EXE uses
 * MM_TWIPS and MM_HIMETRIC, and PBRUSH, PRINTMAN and WINTUTOR use
 * MM_ANISOTROPIC. So the general transform is REQUIRED - an
 * implementation of the five fixed modes alone would miss the case four
 * of the six actually use.
 *
 * **MM_TEXT IS +1 DOWN AND EVERY OTHER FIXED MODE IS +y UP**, which is
 * the one thing about this that reliably surprises people: in
 * MM_LOENGLISH and its relatives a larger y is FURTHER UP THE PAGE,
 * because they describe paper rather than a screen.
 */
#define MM_TEXT         1
#define MM_LOMETRIC     2
#define MM_HIMETRIC     3
#define MM_LOENGLISH    4
#define MM_HIENGLISH    5
#define MM_TWIPS        6
#define MM_ISOTROPIC    7
#define MM_ANISOTROPIC  8

int      SetMapMode(HDC hdc, int mode);

/*
 * **REGIONS: A SHAPE THAT IS NOT A RECTANGLE**, which eight of the
 * twenty-four shipped applications want and which milestone 4 deferred.
 * The set operations and the scan conversion are in region.c, which
 * knows nothing about handles; this is the GDI object over them, in
 * gdirgn.c. See region.h.
 */
HRGN     CreateRectRgn(int l, int t, int r, int b);
HRGN     CreateRectRgnIndirect(const RECT *rc);
HRGN     CreatePolygonRgn(const POINT *pts, int n, int mode);
BOOL     SetRectRgn(HRGN h, int l, int t, int r, int b);
int      CombineRgn(HRGN dst, HRGN a, HRGN b, int op);
int      OffsetRgn(HRGN h, int dx, int dy);
BOOL     PtInRegion(HRGN h, int x, int y);
BOOL     RectInRegion(HRGN h, const RECT *rc);
BOOL     EqualRgn(HRGN a, HRGN b);
int      GetRgnBox(HRGN h, RECT *out);

BOOL     FillRgn(HDC hdc, HRGN h, HBRUSH hbr);
BOOL     PaintRgn(HDC hdc, HRGN h);
BOOL     InvertRgn(HDC hdc, HRGN h);
BOOL     FrameRgn(HDC hdc, HRGN h, HBRUSH hbr, int w, int hgt);

BOOL     Polygon(HDC hdc, const POINT *pts, int n);
BOOL     Polyline(HDC hdc, const POINT *pts, int n);
int      SetPolyFillMode(HDC hdc, int mode);
int      GetPolyFillMode(HDC hdc);
DWORD    GetCurrentPosition(HDC hdc);

/*
 * The DC's own clip, which is what a program narrows. `SelectClipRgn`
 * with a null region takes the narrowing away again, which is how every
 * one of them puts it back.
 */
int      SelectClipRgn(HDC hdc, HRGN h);
int      ExcludeClipRect(HDC hdc, int l, int t, int r, int b);
int      IntersectClipRect(HDC hdc, int l, int t, int r, int b);
int      OffsetClipRgn(HDC hdc, int dx, int dy);
int      GetClipBox(HDC hdc, RECT *out);
int      GetMapMode(HDC hdc);
DWORD    SetWindowOrg(HDC hdc, int x, int y);
DWORD    SetWindowExt(HDC hdc, int x, int y);
DWORD    SetViewportExt(HDC hdc, int x, int y);
DWORD    GetWindowOrg(HDC hdc);
DWORD    GetWindowExt(HDC hdc);
DWORD    GetViewportOrg(HDC hdc);
DWORD    GetViewportExt(HDC hdc);

/* Points converted in place, both directions. `n` of them, which is
   what the API takes: a program converts a whole polygon at once. */
BOOL     LPtoDP(HDC hdc, POINT *pts, int n);
BOOL     DPtoLP(HDC hdc, POINT *pts, int n);

/*
 * `a * b / c` in more than sixteen bits of intermediate, rounded to
 * nearest, clamped to a sixteen-bit result and answering -32768 for a
 * zero divisor because that is what the documentation says. GDI
 * exported it because every mapping-mode calculation needs it and a
 * 1993 program could not write one that did not overflow. It is in
 * win16gdi.c, which is where it has been since 16.1.
 */
int      W16MulDiv(int a, int b, int c);

/* The origin drawing is relative to. BeginPaint points it at the client
   area so an application can draw at 0,0 and mean its own top left. */
DWORD    SetViewportOrg(HDC hdc, int x, int y);

/* The DC's own bound, which is not the application's clip: see the note
   in dc.c beside the two calls that used to confuse the two. */
void     SetClipRect(HDC hdc, int l, int t, int r, int b);

/* An information context: the caller's own DC, deleted with DeleteDC
   rather than released. */
HDC      CreateIC(void);

/* Pixels. */
COLORREF SetPixel(HDC hdc, int x, int y, COLORREF c);
COLORREF GetPixel(HDC hdc, int x, int y);

/* Blits. */
int      PatBlt(HDC hdc, int x, int y, int w, int h, DWORD rop);
int      BitBlt(HDC dst, int x, int y, int w, int h,
                HDC src, int sx, int sy, DWORD rop);

/*
 * A blit of a surface onto itself, plus the rectangle it could not fill.
 * USER exports it rather than GDI, because in 1993 scrolling was a
 * window's business; the blit is here because that is what it is. See
 * blt.c, and ScrollWindow, which is this with the DC found for you.
 */
BOOL     ScrollDC(HDC hdc, int dx, int dy, const RECT *scroll,
                  const RECT *clip, HRGN update_rgn, RECT *update);

/* The update rectangle is the half nobody can see, so every case in
   here is worked out on paper. See blt.c. */
void     scrolldc_selftest(void);
void     dc_hidden_selftest(void);

/* Shapes. MoveTo returns the previous position packed the SDK's way. */
DWORD    MoveTo(HDC hdc, int x, int y);
int      LineTo(HDC hdc, int x, int y);
int      Rectangle(HDC hdc, int l, int t, int r, int b);

/*
 * A rectangle with rounded corners, which is one of the few shapes 3.x
 * drew that a straight rectangle cannot stand in for: CALC draws its
 * display box with one.
 */
int      RoundRect(HDC hdc, int l, int t, int r, int b, int ew, int eh);

/*
 * **TEXTMETRIC, FIELD FOR FIELD AS THE SDK DECLARES IT**, on exactly the
 * terms RECT and MSG are: an application reads this structure directly,
 * so its shape is a fact about Windows rather than about this build.
 *
 * **THIRTY-ONE BYTES, PACKED**, which was ASKED rather than remembered:
 * nine BYTE fields land on an odd offset in the middle, so whether
 * `tmOverhang` sits at 25 or 26 decides every field after it. Open
 * Watcom's own Win16 header was compiled with each candidate size until
 * one of them built - 31 - and with 32 to check the test could fail.
 * That is the same question MSG got wrong in 16.1 and the same way of
 * settling it.
 */
#pragma pack(1)
typedef struct {
    int16_t tmHeight;
    int16_t tmAscent;
    int16_t tmDescent;
    int16_t tmInternalLeading;
    int16_t tmExternalLeading;
    int16_t tmAveCharWidth;
    int16_t tmMaxCharWidth;
    int16_t tmWeight;
    uint8_t tmItalic;
    uint8_t tmUnderlined;
    uint8_t tmStruckOut;
    uint8_t tmFirstChar;
    uint8_t tmLastChar;
    uint8_t tmDefaultChar;
    uint8_t tmBreakChar;
    uint8_t tmPitchAndFamily;
    uint8_t tmCharSet;
    int16_t tmOverhang;
    int16_t tmDigitizedAspectX;
    int16_t tmDigitizedAspectY;
} TEXTMETRIC;
#pragma pack()

/* tmPitchAndFamily. The low bit says variable pitch; the family is the
   high nibble. Ours is a variable-pitch sans face, so FF_SWISS. */
#define TMPF_FIXED_PITCH  0x01
#define FF_SWISS          0x20

/*
 * **LOGFONT, FIELD FOR FIELD**, on exactly the terms TEXTMETRIC and MSG
 * are declared: an application builds one of these and hands it over, so
 * its shape is a fact about Windows.
 *
 * It is here because the offset was WRONG. `W16CreateFontIndirect` read
 * the weight at offset 4 from a constant typed here rather than asked
 * for, and offset 4 is `lfEscapement` - which is zero in every font
 * anybody ever asks for, so **every CreateFontIndirect since 16.6
 * returned the regular face and a program asking for bold got it and
 * could not tell**. Nothing in this project had ever asked for a bold
 * font through the API, so nothing could have noticed.
 *
 * A Win16 `int` is two bytes, so the five ints are at 0, 2, 4, 6 and 8,
 * eight bytes follow them, and the face name is thirty-two: fifty in
 * all, which the assertion below is what makes true rather than
 * believed. Checked against Open Watcom's own `win16.h` rather than
 * remembered, the same way TEXTMETRIC's thirty-one was settled.
 */
#define LF_FACESIZE       32

#pragma pack(1)
typedef struct {
    int16_t lfHeight;
    int16_t lfWidth;
    int16_t lfEscapement;
    int16_t lfOrientation;
    int16_t lfWeight;
    uint8_t lfItalic;
    uint8_t lfUnderline;
    uint8_t lfStrikeOut;
    uint8_t lfCharSet;
    uint8_t lfOutPrecision;
    uint8_t lfClipPrecision;
    uint8_t lfQuality;
    uint8_t lfPitchAndFamily;
    char    lfFaceName[LF_FACESIZE];
} LOGFONT16;
#pragma pack()

typedef char logfont_is_50_bytes[sizeof(LOGFONT16) == 50 ? 1 : -1];

/* The weight at which a face is bold, which is the one field of a
   LOGFONT this system can honour. */
#define FW_BOLD           700

/*
 * **LOGPEN, LOGBRUSH AND LOGPALETTE, FIELD FOR FIELD**, for the reason
 * LOGFONT16 is here and one more besides: these three are what a
 * METAFILE stores when it records an object, so their shapes are a fact
 * about a file format as well as about a call.
 *
 * Read out of Open Watcom's own `win16.h` rather than remembered - a
 * LOGPEN is a UINT, a POINT and a COLORREF, which is ten bytes, and a
 * LOGBRUSH is a UINT, a COLORREF and an int, which is eight - and then
 * CHECKED against a metafile a 1993 linker wrote: PRINTMAN.EXE's own
 * records hold `0006 0008 0008 ffff 00ff` for a pen and
 * `0000 ffff 00ff ffff` for a brush, which is those layouts exactly.
 */
#pragma pack(1)
typedef struct {
    uint16_t lopnStyle;
    POINT    lopnWidth;
    COLORREF lopnColor;
} LOGPEN16;

typedef struct {
    uint16_t lbStyle;
    COLORREF lbColor;
    int16_t  lbHatch;
} LOGBRUSH16;

typedef struct {
    uint8_t peRed, peGreen, peBlue, peFlags;
} PALETTEENTRY;

typedef struct {
    uint16_t     palVersion;
    uint16_t     palNumEntries;
    PALETTEENTRY palPalEntry[1];
} LOGPALETTE16;

/*
 * **A BITMAP IS FOURTEEN BYTES AND TWO OF ITS FIELDS ARE BYTES IN THE
 * MIDDLE OF IT.** bmPlanes at 8 and bmBitsPixel at 9 put the far
 * pointer at 10, which is even and is not a multiple of four - so a
 * compiler aligning to the natural boundary moves it and every field
 * after it. The layout was measured by compiling Open Watcom's own
 * declaration with an assertion on the size and on all seven offsets,
 * and then again with bmBitsPixel at 10 to watch it fail.
 *
 * This is what CreateBitmapIndirect is handed, which is the whole of
 * why it is here: five arguments the caller has already written down.
 */
typedef struct {
    int16_t  bmType;
    int16_t  bmWidth;
    int16_t  bmHeight;
    int16_t  bmWidthBytes;
    uint8_t  bmPlanes;
    uint8_t  bmBitsPixel;
    DWORD    bmBits;            /* a far pointer, not one of ours */
} BITMAP16;
#pragma pack()

typedef char bitmap16_is_14_bytes[sizeof(BITMAP16) == 14 ? 1 : -1];

typedef char logpen_is_10_bytes[sizeof(LOGPEN16) == 10 ? 1 : -1];
typedef char logbrush_is_8_bytes[sizeof(LOGBRUSH16) == 8 ? 1 : -1];
typedef char palentry_is_4_bytes[sizeof(PALETTEENTRY) == 4 ? 1 : -1];

/*
 * **THERE IS NO HARDWARE PALETTE HERE, AND THAT IS NOT A SIMPLIFICATION.**
 * 3.x ran in sixteen colours and a program that wanted others asked the
 * driver to realize a LOGICAL palette into the hardware's own; this
 * kernel paints the sixteen measured VGA colours into a truecolour
 * buffer, exactly as a period SVGA driver at 256 colours or more did,
 * and such a driver realized nothing either.
 *
 * So a palette is an object that REMEMBERS its entries, SelectPalette
 * and RealizePalette succeed and change no pixel, and the two calls
 * that ask the palette a question - the nearest index, and what the
 * system palette holds - answer out of the entries and out of the
 * sixteen colours `wm.c` already draws with. That is the same rule
 * `GetDeviceCaps(NUMCOLORS)` follows since 16.14: sixteen is the truthful
 * answer rather than the convenient one.
 */
typedef HANDLE16 HPALETTE;

HPALETTE CreatePalette(const LOGPALETTE16 *pal);

/* GetBitmapBits and SetBitmapBits on flat memory, ROOM bytes of it: the
   Win16 entry points and Win32s's both. See win16gdi.c. */
LONG gdi_get_bitmap_bits(WORD hbm, LONG count, void *buf, uint32_t room);
LONG gdi_set_bitmap_bits(WORD hbm, LONG count, const void *buf, uint32_t room);
HPALETTE SelectPalette(HDC hdc, HPALETTE pal, BOOL background);
UINT     RealizePalette(HDC hdc);
UINT     GetPaletteEntries(HPALETTE pal, UINT start, UINT n,
                           PALETTEENTRY *out);
UINT     SetPaletteEntries(HPALETTE pal, UINT start, UINT n,
                           const PALETTEENTRY *in);
UINT     GetSystemPaletteEntries(HDC hdc, UINT start, UINT n,
                                 PALETTEENTRY *out);
UINT     GetNearestPaletteIndex(HPALETTE pal, COLORREF c);
COLORREF GetNearestColor(HDC hdc, COLORREF c);

/* StretchBlt modes. The blitter samples nearest neighbour, so
   STRETCH_DELETESCANS is what it does whatever it is told; see
   SetStretchBltMode. */
#define BLACKONWHITE         1
#define WHITEONBLACK         2
#define COLORONCOLOR         3
#define STRETCH_ANDSCANS     BLACKONWHITE
#define STRETCH_ORSCANS      WHITEONBLACK
#define STRETCH_DELETESCANS  COLORONCOLOR

int      SetStretchBltMode(HDC hdc, int mode);
int      GetStretchBltMode(HDC hdc);

/* An ellipse inscribed in a rectangle, which is RoundRect's corner
   arithmetic with the corner as large as the rectangle. */
int      Ellipse(HDC hdc, int l, int t, int r, int b);

BOOL     GetTextMetrics(HDC hdc, TEXTMETRIC *tm);

/*
 * One character in the DC's selected font, in logical units: its advance
 * and its A, B and C. Answers 0 for the system font, whose callers keep
 * their own answers, and 1 for a TrueType face. And the face name the DC
 * will draw with, which for a request for Arial is Liberation Sans.
 */
int         gdi_char_metrics(HDC hdc, uint8_t c, int *adv, int *a, int *b,
                             int *cw);
const char *gdi_face_name(HDC hdc);

/* A font from a LOGFONT, for native code - see tfont.h for what it maps
   to. The raster names come back as the system font itself. */
HFONT       CreateFontIndirect(const LOGFONT16 *lf);

/* The system font's TEXTMETRIC whatever a DC holds - what an enumeration
   reports for it. */
void        gdi_system_metrics(TEXTMETRIC *tm);
int      FillRect(HDC hdc, const RECT *r, HBRUSH brush);
int      FrameRect(HDC hdc, const RECT *r, HBRUSH brush);
int      InvertRect(HDC hdc, const RECT *r);
int      DrawFocusRect(HDC hdc, const RECT *r);

/* Text. */
int      TextOut(HDC hdc, int x, int y, const char *s, int n);
DWORD    GetTextExtent(HDC hdc, const char *s, int n);

/*
 * How much extra space to distribute, and over how many break
 * characters. Both TextOut and GetTextExtent honour it, which is the
 * whole point: see just_width in shape.c.
 */
int      SetTextJustification(HDC hdc, int extra, int count);

/* Checked by DRAWING it, because the measurement agreeing with the
   drawing is the whole of what it is for. See shape.c. */
void     just_selftest(void);

/* Where DrawText breaks a line, through DT_CALCRECT - so the answer is a
   line count and every expected one is arithmetic. See shape.c. */
void     dt_selftest(void);
void     rr_selftest(void);

/*
 * 3.x captions were set in a bold system font. There is no stock index for
 * it in the SDK because DrawCaption reached for the face directly, so this
 * stands in for that until there is a real font table.
 */
HFONT    gdi_system_font_bold(void);

#endif
