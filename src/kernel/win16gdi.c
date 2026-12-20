/*
 * win16gdi.c - the GDI entry points that cannot name their implementation
 * directly.
 *
 * There is one, which is the useful thing about this file: of the sixteen
 * GDI functions milestone 16.1 exposed, fifteen take nothing but handles,
 * coordinates and colours, so spec/gdi.spec names the native function and
 * no code was written at all. Only GetTextExtent takes a pointer, and a
 * pointer is the one thing that cannot cross this boundary unchanged -
 * a Win16 caller has selector:offset where the kernel has a flat address.
 */

#include "seg.h"
#include "ldt.h"
#include "gdi.h"
#include "win16.h"
#include "win16seg.h"
#include "region.h"
#include "fb.h"
#include "gdiobj.h"
#include "dib.h"
#include "metafile.h"
#include "font.h"
#include "tfont.h"
#include "compat.h"
#include "win16kernel.h"
#include "serial.h"
#include "dosfs.h"
#include "vfs.h"
#include "kalloc.h"
#include "profile.h"
#include "prdc.h"
#include "atm.h"

static int str_eq_nocase(const char *a, const char *b)
{
    for (; *a && *b; a++, b++) {
        char x = *a, y = *b;

        if (x >= 'a' && x <= 'z') x = (char)(x - 'a' + 'A');
        if (y >= 'a' && y <= 'z') y = (char)(y - 'a' + 'A');
        if (x != y) return 0;
    }
    return *a == *b;
}

DWORD W16GetTextExtent(WORD hdc, DWORD lpsz, int n)
{
    const char *s = (const char *)w16_ptr(lpsz);

    if (!s) {
        kprintf("gdi: GetTextExtent(0x%08x) is not reachable\n", lpsz);
        return 0;
    }

    /*
     * A negative count means "to the NUL", which is what a caller that has
     * not measured its own string passes. The native function wants a real
     * length.
     */
    if (n < 0) {
        n = 0;
        while (s[n] && n < 32767) n++;
    }

    return GetTextExtent(hdc, s, n);
}

/*
 * TextOut's count is a real count rather than a terminator, so unlike
 * GetTextExtent above there is nothing to measure: a program drawing a
 * fixed run out of the middle of a buffer passes the length it means.
 */
int W16TextOut(WORD hdc, int x, int y, DWORD lpsz, int n)
{
    const char *s = (const char *)w16_ptr(lpsz);

    if (!s) {
        kprintf("gdi: TextOut(0x%08x) is not reachable\n", lpsz);
        return 0;
    }
    return TextOut((HDC)hdc, x, y, s, n);
}

int W16GetClipBox(WORD hdc, DWORD lprc)
{
    RECT *r = (RECT *)w16_ptr(lprc);

    if (!r) return 0;
    return GetClipBox((HDC)hdc, r);
}


/* ---- the rest of CLOCK's list, milestone 16.6 ----------------------- */

/*
 * MulDiv multiplies two 16-bit values into 32 bits and then divides,
 * which is the whole reason it exists: a program scaling a coordinate
 * cannot do `a * b / c` in sixteen bits without losing the top of the
 * product. Rounded to nearest, and that rounding is specified rather
 * than incidental.
 */
int W16MulDiv(int a, int b, int c)
{
    long p;

    if (c == 0) return -32768;          /* what the documentation says */

    p = (long)a * (long)b;
    if ((p < 0) != (c < 0)) p -= c / 2;
    else                    p += c / 2;

    p /= c;
    if (p > 32767) return 32767;
    if (p < -32768) return -32768;
    return (int)p;
}

/*
 * The nearest colour the device can actually show. This is a truecolour
 * framebuffer - see "The display" - so every colour is available and the
 * nearest one is the one asked for. On a 16-colour device this mattered
 * and a program used it to avoid dithering.
 */
DWORD W16GetNearestColor(WORD hdc, DWORD c)
{
    (void)hdc;
    return c;
}

/*
 * **THE OBJECTS THIS DEVICE HAS, IN ONE PLACE.** These are the tables
 * `EnumObjects` walks, and they are at file scope so that
 * `GetDeviceCaps(NUMPENS)` and `GetDeviceCaps(NUMBRUSHES)` can COUNT
 * them rather than carry a second copy of the answer. Two numbers for
 * one measurement is how the one nobody enumerates with drifts, which is
 * the rule `GetSystemMetrics` has followed since 16.6 and
 * `GetSystemPaletteEntries` since 16.25.
 *
 * A brush is the two solid kinds plus one per hatch, which is why the
 * count below is `2 + HATCHES`.
 */
static const uint16_t PENS[] = {
    PS_SOLID, PS_DASH, PS_DOT, PS_DASHDOT, PS_DASHDOTDOT, PS_NULL,
    PS_INSIDEFRAME
};
static const uint16_t HATCHES[] = {
    HS_HORIZONTAL, HS_VERTICAL, HS_FDIAGONAL, HS_BDIAGONAL,
    HS_CROSS, HS_DIAGCROSS
};

/*
 * GetDeviceCaps, and the values a program actually branches on. A 1993
 * application asks this to decide whether it can use colour, how many
 * pixels it has, and whether it is drawing on a printer.
 */
#define DRIVERVERSION   0
#define TECHNOLOGY      2
#define HORZSIZE        4
#define VERTSIZE        6
#define HORZRES         8
#define VERTRES        10
#define BITSPIXEL      12
#define PLANES         14
#define NUMBRUSHES     16
#define NUMPENS        18
#define NUMMARKERS     20
#define NUMFONTS       22
#define NUMCOLORS      24
#define LOGPIXELSX     88
#define LOGPIXELSY     90
#define SIZEPALETTE   104
#define DT_RASDISPLAY   1

int W16GetDeviceCaps(WORD hdc, int index)
{
    struct dc *d = dc_get((HDC)hdc);
    int pv;

    if (d && d->pr && prdc_devcaps(d, index, &pv)) return pv;

    switch (index) {
    case DRIVERVERSION: return 0x030A;          /* 3.10, as GetVersion */
    case TECHNOLOGY:    return DT_RASDISPLAY;
    case HORZRES:       return (int)fb_width();
    case VERTRES:       return (int)fb_height();

    /*
     * Millimetres, which is what HORZSIZE means and which nothing can
     * actually know: a framebuffer has no idea how large the panel is.
     * These are the numbers for a 96 DPI display of this pixel size,
     * which is what LOGPIXELS says below, so the two agree.
     */
    case HORZSIZE:      return (int)fb_width() * 254 / 960;
    case VERTSIZE:      return (int)fb_height() * 254 / 960;

    /*
     * **ONE BIT IN FOUR PLANES, WHICH IS WHAT A SIXTEEN-COLOUR 3.1
     * DISPLAY SAID**, read out of the drivers' own GDIINFO in 17.10:
     * VGA.DRV at 640x480 and SUPERVGA.DRV at 800x600 both answer 1 and
     * 4 with sixteen colours, where SVGA256.DRV answers 8, 1 and twenty.
     * This system paints sixteen colours and says NUMCOLORS 16 below,
     * so the device it is is SUPERVGA's.
     *
     * It said 24 and 1 until then, and **WINHELP.EXE computes the colour
     * count as `1 << (PLANES * BITSPIXEL)` in a sixteen-bit register**,
     * disassembled: twenty-four shifts the one out of AX, nought is not
     * more than one, and it took the display for MONOCHROME and drew
     * every jump in black rather than green. Second program to read a
     * colour count its own way, after WINMINE's NUMCOLORS in 16.14.
     *
     * **AND SINCE NOVEMBER 2026 IT IS 16 AND 1, A 65K-COLOUR DISPLAY** -
     * see DISPLAY_BITS. The real WINHELP's sum is then 1 << 16 in a
     * sixteen-bit register, which is nought again: Microsoft's own viewer
     * draws its jumps in black on this display, as it would have on a
     * 1993 hicolor card. The Help this system ships is native and reads
     * none of this.
     */
    case BITSPIXEL:     return DISPLAY_BITS;
    case PLANES:        return 1;

    /*
     * **SIXTEEN, AND THE -1 THAT WAS HERE WAS AN ASSUMPTION NOBODY HAD
     * TESTED.** The note this replaces said NUMCOLORS is documented as
     * -1 on a device with no colour table, and that "a program reading
     * it as a count gets a negative number and takes the truecolour
     * path, which is the right one". Milestone 16.14 is where a program
     * finally read it, and it does the opposite: WINMINE.EXE asks for
     * NUMCOLORS and nothing else, compares it against sixteen, and on a
     * negative answer loads its MONOCHROME bitmaps. A colour machine
     * running a black and white Minesweeper is something somebody in
     * 1993 would have noticed at once, which is decision 10's test.
     *
     * And sixteen is the truthful answer here rather than a convenient
     * one. See "The display" - this system paints 3.x's sixteen measured
     * VGA colours into a truecolour buffer, exactly as a period SVGA
     * driver did, so sixteen is what a program choosing artwork by
     * colour count can actually see. BITSPIXEL still says 24 and the two
     * do not disagree: one describes the surface and the other the
     * palette on it.
     */
    /*
     * **65,536 DOES NOT FIT IN THE ANSWER**, which is a sixteen-bit int,
     * so a hicolor display has to say something else - and no 16-bit
     * driver ships on the 3.11 media to read the answer out of. -1 is
     * what Win32 later documented, and the real WINMINE.EXE would take it
     * for monochrome: its test is `GetDeviceCaps(NUMCOLORS) > 2`, signed,
     * disassembled. The largest positive count is the choice made in
     * November 2026, so every program reading a count sees colour.
     */
    case NUMCOLORS:     return 32767;
    case SIZEPALETTE:   return 0;

    /*
     * **AND THESE ARE THE SAME MISTAKE NUMCOLORS WAS, ONE INDEX ALONG.**
     * They fell through to the zero below, and a count of zero is not a
     * harmless unknown: **a program SIZES AN ALLOCATION from it.**
     * PBRUSH.EXE asks for NUMPENS, is told none, calls
     * `GlobalAlloc(GMEM_MOVEABLE, 0)` for the table it means to fill,
     * and then has its own `EnumObjects` callback write a word into
     * offset zero of it - because EnumObjects enumerates seven pens
     * whatever this said.
     *
     * A zero-byte block here is one byte with a limit of zero, so that
     * word write is two bytes into a one-byte segment. **The physical
     * processor refuses it and TCG does not check**, which is why it was
     * a #GP under KVM and nothing at all under emulation - see "One
     * fault seen only under KVM, in PBRUSH", where it was found.
     *
     * So the answer has to agree with what EnumObjects will hand over,
     * which is why it is counted from the tables above rather than
     * typed. Markers are a plotter's and there are none; there is one
     * font family, which is what EnumFontFamilies enumerates and what
     * "A font we are allowed to ship" says there is.
     */
    case NUMPENS:       return (int)(sizeof PENS / sizeof PENS[0]);
    case NUMBRUSHES:    return 2 + (int)(sizeof HATCHES / sizeof HATCHES[0]);
    case NUMMARKERS:    return 0;
    case NUMFONTS:      return 1;

    case LOGPIXELSX:
    case LOGPIXELSY:    return 96;

    /*
     * **WHAT THE DISPLAY CAN DO WITH A BITMAP**, which fell through to the
     * nought below: a device that says it cannot blit, stretch or take a
     * DIB is one a program will not draw a picture on. Photoshop 3 asks
     * it of every DC it draws through. The documented capabilities of a
     * 3.1 display without a palette: BITBLT, BITMAP64, GDI20_OUTPUT,
     * DI_BITMAP, DIBTODEV, BIGFONT, STRETCHBLT, FLOODFILL, STRETCHDIB.
     */
    case 38:            return 0x3E99;              /* RASTERCAPS */

    default:            return 0;
    }
}

int W16SetROP2(WORD hdc, int mode)
{
    return SetROP2((HDC)hdc, mode);
}

WORD W16SetTextAlign(WORD hdc, WORD flags)
{
    return (WORD)SetTextAlign((HDC)hdc, (UINT)flags);
}

/*
 * ExtTextOut: the opaque fill, the clipping rectangle and the spacing
 * array. **The last two were ignored until 17.9**, with a comment saying
 * so, and a terminal emulator is what they are for: TERMINAL.EXE draws
 * each row as one ExtTextOut with an array of 256 equal advances, which
 * is how a proportional system font is made to stand on a grid - and
 * ignored, every column after a narrow letter drifted left, so a cursor
 * position request placed text where the remote did not put it. Ours
 * and Microsoft's both drew that way here.
 *
 * The spacing array is honoured by drawing a character at a time at the
 * positions it gives, which is what it means, for left-aligned text
 * without TA_UPDATECP; anything else is drawn whole as before, because
 * per-character placement of right or centred text needs the total
 * first and no caller here has asked. The clip is the DC's own region
 * intersected for the duration, so nothing outside the rectangle is
 * touched and the caller's clip is what it was afterwards.
 */
#define ETO_OPAQUE  0x0002
#define ETO_CLIPPED 0x0004

int W16ExtTextOut(WORD hdc, int x, int y, WORD options, DWORD lprc,
                  DWORD lpsz, int n, DWORD lpdx)
{
    const RECT *rc = (const RECT *)w16_ptr(lprc);
    const char *s = (const char *)w16_ptr(lpsz);
    const int16_t *dx = (const int16_t *)w16_ptr(lpdx);
    int clipped = 0, r, i;

    if ((options & ETO_CLIPPED) && rc && SaveDC((HDC)hdc)) {
        clipped = 1;
        IntersectClipRect((HDC)hdc, rc->left, rc->top, rc->right,
                          rc->bottom);
    }

    /*
     * The opaque flag fills the rectangle with the BACKGROUND colour,
     * not with a brush the caller chose - so a temporary solid brush is
     * the honest way to say it, and it is deleted rather than leaked
     * into the object table.
     */
    if ((options & ETO_OPAQUE) && rc) {
        HBRUSH b = CreateSolidBrush(GetBkColor((HDC)hdc));

        if (b) { FillRect((HDC)hdc, rc, b); DeleteObject(b); }
    }

    /*
     * **NO STRING IS NOT A FAILURE.** ExtTextOut with ETO_OPAQUE, a
     * rectangle and a count of nought is the era's fastest way to fill a
     * rectangle with a solid colour - one call, no brush - and
     * PowerPoint 4 paints its slides that way. Answered FALSE, every
     * fill read as a GDI failure and it said system resources were
     * insufficient to draw everything correctly.
     */
    r = (n == 0) ? 1 : 0;
    if (s && dx && n > 0 && (GetTextAlign((HDC)hdc) & 7) == TA_LEFT) {
        for (i = 0; i < n; i++) {
            TextOut((HDC)hdc, x, y, s + i, 1);
            x += dx[i];
        }
        r = 1;
    } else if (s) {
        r = TextOut((HDC)hdc, x, y, s, n);
    }

    if (clipped) RestoreDC((HDC)hdc, -1);
    return r;
}

/*
 * A LOGFONT is mapped to a face once, here - see tfont.h - and the
 * raster names the desktop mostly asks for come back as the system font,
 * exactly the handle they always got.
 *
 * The structure is declared in gdi.h rather than reached through an
 * offset typed here, which is what 16.15 had to fix: the offset was 4,
 * `lfWeight` is at 8, and the field being read was the escapement.
 */
WORD W16CreateFontIndirect(DWORD lplf)
{
    const LOGFONT16 *lf = (const LOGFONT16 *)w16_ptr(lplf);

    if (!lf) return 0;
    return (WORD)gdi_create_font(lf);
}

/*
 * **CreateFont IS CreateFontIndirect WITH THE STRUCTURE SPREAD OVER THE
 * STACK**, and there is nothing else to it. Fourteen arguments, of which
 * eight are bytes that PASCAL pushes as words apiece.
 *
 *
 * **THE BYTE ARGUMENTS ARRIVE WITH JUNK IN THEIR HIGH BYTE**, measured:
 * CHARMAP's italic came in as 0x100 and WINHELP's as 0x200, because a
 * PASCAL push of a byte is a push of whatever register held it. So every
 * one is masked to the byte the LOGFONT field is, and an unmasked one
 * would make Help's index italic.
 */
WORD W16CreateFont(int height, int width, int esc, int orient, int weight,
                   WORD italic, WORD underline, WORD strikeout, WORD charset,
                   WORD outprec, WORD clipprec, WORD quality, WORD pitch,
                   DWORD lpszFace)
{
    const char *face = (const char *)w16_ptr(lpszFace);
    LOGFONT16 lf;
    int i;

    for (i = 0; i < (int)sizeof(lf); i++) ((uint8_t *)&lf)[i] = 0;
    lf.lfHeight         = (int16_t)height;
    lf.lfWidth          = (int16_t)width;
    lf.lfEscapement     = (int16_t)esc;
    lf.lfOrientation    = (int16_t)orient;
    lf.lfWeight         = (int16_t)weight;
    lf.lfItalic         = (uint8_t)italic;
    lf.lfUnderline      = (uint8_t)underline;
    lf.lfStrikeOut      = (uint8_t)strikeout;
    lf.lfCharSet        = (uint8_t)charset;
    lf.lfOutPrecision   = (uint8_t)outprec;
    lf.lfClipPrecision  = (uint8_t)clipprec;
    lf.lfQuality        = (uint8_t)quality;
    lf.lfPitchAndFamily = (uint8_t)pitch;
    for (i = 0; face && face[i] && i < LF_FACESIZE - 1; i++)
        lf.lfFaceName[i] = face[i];

    return (WORD)gdi_create_font(&lf);
}

/*
 * **GetCharWidth IS WHAT A PROGRAM LAYS CHARACTERS OUT WITH**, one at a
 * time rather than a string at a time, and it is how CHARMAP builds a
 * grid with every glyph in its own cell.
 *
 * The range is INCLUSIVE at both ends, so the buffer holds
 * last - first + 1 entries, and a caller that sizes it for the
 * difference alone writes off the end of its own array.
 *
 * A character the font does not have gets the width of the character
 * that WOULD be drawn in its place, which is FONT_MISSING rather than
 * zero - because the answer has to agree with what TextOut does, and
 * TextOut draws a question mark there.
 */
BOOL W16GetCharWidth(WORD hdc, WORD first, WORD last, DWORD lpBuffer)
{
    int16_t *out = (int16_t *)w16_ptr(lpBuffer);
    unsigned c;

    if (!out || first > last) return 0;

    for (c = first; c <= last; c++) {
        int adv;

        if (!gdi_char_metrics((HDC)hdc, (uint8_t)c, &adv, 0, 0, 0))
            adv = font_char_width((char)c);
        *out++ = (int16_t)adv;
    }

    return 1;
}

/*
 * **EnumFontFamilies HANDS THE PROGRAM A STRUCTURE IT DID NOT SUPPLY**,
 * which no other entry point here does: everywhere else a far pointer
 * comes IN from 16-bit code and is converted, and here two have to go
 * OUT. So the LOGFONT and the TEXTMETRIC are built in a global block -
 * real Win16 memory with a real selector - and freed afterwards, which
 * is what Windows itself did with them.
 *
 * The callback is 16-bit code entered from the kernel, the same door
 * LineDDA uses, with the arguments in PASCAL order: the two far
 * pointers, the font type, and the caller's own long.
 *
 * **A FAMILY PER CALL, AND THEN A STYLE PER CALL.** With no family
 * named, a program is told about every family once - the system font,
 * which is a bitmap, and the three Liberation families, which are
 * TrueType - and that is how CHARMAP and the font chooser fill their
 * lists. With a family named it is told about every font IN it: one for
 * the system font, four for a TrueType family, regular, bold, italic and
 * bold italic. A name that is none of these is told nothing, because a
 * program asking for a face that is not here has to learn there is none
 * rather than lay a dialog out around one it will never get.
 *
 * **THE NAMES ARE LIBERATION'S OWN.** A request for Arial is mapped to
 * Liberation Sans when a font is made, but an enumeration says what is
 * here, and what is here is not Arial - see "A font we are allowed to
 * ship".
 *
 * A TrueType callback is handed a NEWTEXTMETRIC, which is a TEXTMETRIC
 * with four more fields: the style flags, the em in font units, and the
 * cell and average width at that em. RASTER_FONTTYPE for the system font
 * is the truth too: it is a bitmap, so a program offering point sizes
 * offers one.
 */
#define RASTER_FONTTYPE    0x0001
#define TRUETYPE_FONTTYPE  0x0004

#define NTM_ITALIC   0x00000001
#define NTM_BOLD     0x00000020
#define NTM_REGULAR  0x00000040

#pragma pack(1)
typedef struct {
    TEXTMETRIC tm;
    uint32_t   ntmFlags;
    uint16_t   ntmSizeEM;
    uint16_t   ntmCellHeight;
    uint16_t   ntmAvgWidth;
} NEWTEXTMETRIC16;
#pragma pack()

typedef char newtextmetric_is_41_bytes[sizeof(NEWTEXTMETRIC16) == 41 ? 1 : -1];

/* One callback: the LOGFONT and the metric in one global block, the
   LOGFONT first so that its far pointer is the block's own. */
/*
 * **THE FONT IS AN ENUMLOGFONT, NOT A LOGFONT**: the LOGFONT, then the
 * full name in 64 bytes and the style name in 32. That is what 3.1 hands
 * an EnumFontFamilies callback, and Excel 5's copies all 146 bytes and
 * files each font under its style name at offset 114 - which was past
 * the end of the block here, so it read garbage and its font list came
 * out empty. A raster font gets the same shape, with "Regular".
 */
#define ELF_FULLNAME  64
#define ELF_STYLE     32
#define ENUMLOGFONT16 (sizeof(LOGFONT16) + ELF_FULLNAME + ELF_STYLE)

static int enum_call(DWORD proc, DWORD data, const LOGFONT16 *lf,
                     const NEWTEXTMETRIC16 *ntm, int type,
                     const char *full, const char *style)
{
    WORD sel, args[7];
    uint8_t *block;
    struct win16_ctx cc;
    int rc = 0, i;

    sel = W16GlobalAlloc(0x0040 /* GMEM_ZEROINIT */,
                         ENUMLOGFONT16 + sizeof(NEWTEXTMETRIC16));
    if (!sel) return 0;
    block = (uint8_t *)w16_ptr((DWORD)sel << 16);
    if (!block) { W16GlobalFree(sel); return 0; }

    *(LOGFONT16 *)block = *lf;
    for (i = 0; full && full[i] && i < ELF_FULLNAME - 1; i++)
        block[sizeof(LOGFONT16) + i] = (uint8_t)full[i];
    for (i = 0; style && style[i] && i < ELF_STYLE - 1; i++)
        block[sizeof(LOGFONT16) + ELF_FULLNAME + i] = (uint8_t)style[i];
    *(NEWTEXTMETRIC16 *)(block + ENUMLOGFONT16) = *ntm;

    args[0] = sel;                             /* the font, offset 0      */
    args[1] = 0;
    args[2] = sel;                             /* the metric, after it    */
    args[3] = (WORD)ENUMLOGFONT16;
    args[4] = (WORD)type;
    args[5] = (WORD)((data >> 16) & 0xFFFF);
    args[6] = (WORD)(data & 0xFFFF);

    /*
     * **ON THE CALLER'S STACK, WITH THE CALLER'S DS.** This said
     * `win16_call` from 16.15 until 16.33, which passes a NULL data
     * segment - the exact hazard 16.19 recorded for a hook filter and
     * 16.24 met twice more, latent here because CHARMAP's callback
     * copies out of the far pointers it was handed and never writes a
     * static. Writing EnumObjects next door is what found it.
     */
    if (win16_context(&cc))
        rc = (int)(int16_t)win16_call_on(proc, cc.ss, cc.sp, cc.ds, args, 7);

    W16GlobalFree(sel);
    return rc;
}

static void set_face(LOGFONT16 *lf, const char *name)
{
    int i;

    for (i = 0; name[i] && i < LF_FACESIZE - 1; i++) lf->lfFaceName[i] = name[i];
}

static int enum_system(DWORD proc, DWORD data)
{
    LOGFONT16 lf;
    NEWTEXTMETRIC16 ntm;
    int i;

    for (i = 0; i < (int)sizeof(lf); i++) ((uint8_t *)&lf)[i] = 0;
    for (i = 0; i < (int)sizeof(ntm); i++) ((uint8_t *)&ntm)[i] = 0;

    lf.lfHeight         = (int16_t)font_height();
    lf.lfWeight         = 400;
    lf.lfCharSet        = 0;                   /* ANSI_CHARSET */
    lf.lfPitchAndFamily = FF_SWISS;
    set_face(&lf, FONT_FACE_NAME);
    gdi_system_metrics(&ntm.tm);

    return enum_call(proc, data, &lf, &ntm, RASTER_FONTTYPE,
                     FONT_FACE_NAME, "Regular");
}

static int enum_tt(int family, int style, DWORD proc, DWORD data,
                   const char *face)
{
    LOGFONT16 lf;
    NEWTEXTMETRIC16 ntm;
    struct tfont_map m;
    struct tfont t;
    int i;

    for (i = 0; i < (int)sizeof(lf); i++) ((uint8_t *)&lf)[i] = 0;
    for (i = 0; i < (int)sizeof(ntm); i++) ((uint8_t *)&ntm)[i] = 0;

    m.family = family;
    m.style  = style;
    tfont_realize(&m, 0, 0, 0, &t);
    tfont_metrics(&t, &ntm.tm);

    lf.lfHeight         = ntm.tm.tmHeight;
    lf.lfWeight         = (int16_t)((style & TF_BOLD) ? FW_BOLD : 400);
    lf.lfItalic         = (uint8_t)((style & TF_ITALIC) != 0);
    lf.lfCharSet        = 0;
    lf.lfOutPrecision   = 3;                   /* OUT_STROKE_PRECIS  */
    lf.lfClipPrecision  = 2;                   /* CLIP_STROKE_PRECIS */
    lf.lfQuality        = 1;                   /* DRAFT_QUALITY      */
    lf.lfPitchAndFamily = (uint8_t)((family == TF_MONO ? 1 : 2) |
                                    (ntm.tm.tmPitchAndFamily & 0xF0));
    if (!face) face = tfont_family_name(family);
    set_face(&lf, face);

    ntm.ntmFlags = (style == 0 ? NTM_REGULAR : 0) |
                   ((style & TF_BOLD) ? NTM_BOLD : 0) |
                   ((style & TF_ITALIC) ? NTM_ITALIC : 0);
    ntm.ntmSizeEM     = (uint16_t)t.px;
    ntm.ntmCellHeight = (uint16_t)ntm.tm.tmHeight;
    ntm.ntmAvgWidth   = (uint16_t)ntm.tm.tmAveCharWidth;

    {
        static const char *const styles[4] = {
            "Regular", "Bold", "Italic", "Bold Italic"
        };
        char full[ELF_FULLNAME];
        const char *fam = face;
        int n = 0, k;

        for (k = 0; fam[k] && n < ELF_FULLNAME - 1; k++) full[n++] = fam[k];
        if (style) {
            if (n < ELF_FULLNAME - 1) full[n++] = ' ';
            for (k = 0; styles[style & 3][k] && n < ELF_FULLNAME - 1; k++)
                full[n++] = styles[style & 3][k];
        }
        full[n] = 0;
        return enum_call(proc, data, &lf, &ntm, TRUETYPE_FONTTYPE, full,
                         styles[style & 3]);
    }
}

/*
 * The TrueType name a Liberation family stands in for, for a program in
 * compat.c's table and only for one - see COMPAT_FONT_NAMES. Every other
 * program is shown the Liberation names alone, which is what CLAUDE.md
 * settles: a font called Arial that is not Arial is not shown to anybody.
 */
static const char *compat_face(int family)
{
    static const char *const names[TF_FAMILIES] = {
        "Arial", "Times New Roman", "Courier New"
    };

    if (family < 0 || family >= TF_FAMILIES) return 0;
    if (!(compat_flags() & COMPAT_FONT_NAMES)) return 0;
    return names[family];
}

int W16EnumFontFamilies(WORD hdc, DWORD lpszFamily, DWORD proc, DWORD data)
{
    const char *want = (const char *)w16_ptr(lpszFamily);
    int f, s, rc = 1;

    (void)hdc;
    if (!proc) return 0;

    if (!want || !want[0]) {
        rc = enum_system(proc, data);
        for (f = 0; rc && f < tfont_family_count(); f++) {
            if (!tfont_available(f)) continue;
            for (s = 0; s < 3 && !tfont_has_style(f, s); s++) ;
            rc = enum_tt(f, s, proc, data, 0);
        }
        for (f = 0; rc && f < TF_FAMILIES; f++)
            if (compat_face(f) && tfont_available(f))
                rc = enum_tt(f, 0, proc, data, compat_face(f));
        return rc;
    }

    if (str_eq_nocase(want, FONT_FACE_NAME)) return enum_system(proc, data);

    for (f = 0; f < tfont_family_count(); f++) {
        if (!tfont_available(f) || !str_eq_nocase(want, tfont_family_name(f)))
            continue;
        for (s = 0; rc && s < 4; s++)
            if (tfont_has_style(f, s)) rc = enum_tt(f, s, proc, data, 0);
        return rc;
    }

    for (f = 0; f < TF_FAMILIES; f++) {
        if (!compat_face(f) || !tfont_available(f) ||
            !str_eq_nocase(want, compat_face(f)))
            continue;
        for (s = 0; rc && s < 4; s++)
            rc = enum_tt(f, s, proc, data, compat_face(f));
        return rc;
    }
    return 1;
}

/*
 * A discardable bitmap is an ordinary one here: nothing is discarded,
 * for the reason 16.3 records. The flag was a hint that Windows could
 * throw the bits away under pressure and ask for them again.
 */
WORD W16CreateCompatibleBitmap(WORD hdc, int w, int h);

WORD W16CreateDiscardableBitmap(WORD hdc, int w, int h)
{
    return W16CreateCompatibleBitmap(hdc, w, h);
}

/*
 * **COMPATIBLE WITH A MEMORY DC IS COMPATIBLE WITH WHAT IS IN IT**, which
 * for one that still holds its first bitmap is one bit deep: 3.1's
 * CreateCompatibleBitmap answered a monochrome bitmap for it, and a
 * program building a mask depends on that. And a width or height of
 * nought is a 1 by 1 monochrome bitmap rather than a failure, which Excel
 * 5's tutorial asks for and was refused. Only for 16-bit callers: the
 * kernel's own uses want colour whatever DC they name.
 */
WORD W16CreateCompatibleBitmap(WORD hdc, int w, int h)
{
    struct dc *d = dc_get((HDC)hdc);
    HBITMAP bm;
    int mono = 0;

    if (w <= 0 || h <= 0) { w = 1; h = 1; mono = 1; }
    if (d && d->is_memory && !d->pr) {
        struct gdi_obj *sel = obj_get(d->bitmap, OBJ_BITMAP);

        if (!sel || sel->u.bitmap.mono || d->bitmap == gdi_default_bitmap())
            mono = 1;
    }
    bm = CreateCompatibleBitmap((HDC)hdc, w, h);
    if (bm && mono) {
        struct gdi_obj *o = obj_get(bm, OBJ_BITMAP);

        if (o) o->u.bitmap.mono = 1;
    }
    return (WORD)bm;
}


/* ---- the device, and the one there is not, milestone 16.18 ---------- */

/*
 * **CreateDC ON "DISPLAY" IS A SCREEN DC AND CreateDC ON A PRINTER IS
 * ZERO**, and the second half is a decision rather than a gap.
 *
 * Printing is on CLAUDE.md's non-goal list and has been since the file
 * was written. This does not change that: what a program needs in order
 * to START is that the entry point resolves, because the loader refuses
 * a module one import short - so a refusal here is "you cannot print",
 * where an absence is "the program does not run". That distinction is
 * the one 16.2 made for MessageBox and commdlg.spec made for ChooseFont,
 * and it is why those two are stubs rather than omissions.
 *
 * **ZERO IS WHAT A PROGRAM CHECKS FOR.** Every application of the era
 * tested the result of CreateDC before it used one, because a printer
 * that was switched off gave exactly this. So a program told zero puts
 * up its own "cannot print" and carries on, which is the behaviour
 * somebody in 1993 would have seen with no printer attached - and there
 * is no printer attached.
 */
WORD W16CreateDC(DWORD lpdriver, DWORD lpdevice, DWORD lpoutput,
                 DWORD lpinit)
{
    const char *driver = (const char *)w16_ptr(lpdriver);
    const char *device = (const char *)w16_ptr(lpdevice);

    (void)lpoutput; (void)lpinit;

    if (driver && str_eq_nocase(driver, "DISPLAY"))
        return (WORD)GetDC(0);
    if (prdc_wants(driver, device))
        return (WORD)prdc_create(driver, device,
                                 (const char *)w16_ptr(lpoutput),
                                 w16_ptr(lpinit), 0);

    kprintf("gdi: CreateDC(\"%s\", \"%s\") - there is no printer here, "
            "reported as one that is not there\n",
            driver ? driver : "", device ? device : "");
    return 0;
}

/*
 * **Escape IS THE PRINTER**, and the whole of it: STARTDOC, NEWFRAME,
 * ENDDOC and the query a program makes first. Answering zero to a query
 * is "this device does not implement that escape", which is what the
 * documentation says and what a caller of the era handled - and there
 * is no device, because a program only reaches here with a DC that
 * CreateDC refused to give it.
 *
 * Negative would be wrong: that means the escape IS implemented and
 * failed, which invites a program to report an error it cannot explain.
 */
int W16Escape(WORD hdc, int esc, int cb, DWORD lpin, DWORD lpout)
{
    static int told;
    struct dc *d = dc_get((HDC)hdc);

    if (d && d->pr)
        return prdc_escape((HDC)hdc, esc, cb, w16_ptr(lpin), w16_ptr(lpout));

    if (!told) {
        told = 1;
        kprintf("gdi: Escape(%d) - printing is a non-goal, reported as "
                "an escape this device does not have\n", esc);
    }
    return 0;
}

/*
 * A bitmap from the caller's own bits, which is what CreateBitmap is for
 * and what CreateCompatibleBitmap is not: eight of the twenty-four want
 * it, because a program with artwork in its own data has to get it into
 * GDI somehow.
 *
 * **ONE PLANE AND ONE OR TWENTY-FOUR BITS**, because that is what this
 * kernel's surfaces are - see dib.c, where the same decision is made
 * against the same measurement. A caller asking for four planes is
 * asking for the EGA's memory layout and is refused rather than given
 * something the wrong shape.
 */
LONG W16SetBitmapBits(WORD hbm, LONG count, DWORD lpbits);

WORD W16CreateBitmap(int w, int h, WORD planes, WORD bits, DWORD lpbits)
{
    HBITMAP bm;

    /*
     * Four planes of one bit is what GetDeviceCaps says this display is,
     * so a program asking for a bitmap of the device's own shape asks
     * for that - and a blank one is an ordinary bitmap. Planar BITS are
     * refused by name: nothing here has supplied any, so the layout of
     * the planes within a row is unmeasured.
     */
    if (planes == 4 && bits == 1) {
        HBITMAP four = CreateCompatibleBitmap(0, w, h);

        if (four && lpbits)
            kprintf("gdi: CreateBitmap with four planes of bits - the "
                    "planar layout is unmeasured, the bitmap is blank\n");
        return (WORD)four;
    }

    if (planes != 1) {
        kprintf("gdi: CreateBitmap with %u planes, this is a "
                "one-plane device\n", (unsigned)planes);
        return 0;
    }

    bm = CreateCompatibleBitmap(0, w, h);
    if (!bm) return 0;
    if (bits == 1) {
        struct gdi_obj *mo = obj_get(bm, OBJ_BITMAP);
        if (mo) mo->u.bitmap.mono = 1;
    }
    if (!lpbits) return (WORD)bm;               /* left blank, as asked */

    /*
     * **A DEVICE-DEPENDENT BITMAP'S ROWS RUN TOP TO BOTTOM AND ARE
     * PADDED TO A WORD**, both of which differ from a DIB - whose rows
     * run bottom to top and pad to four bytes. Two formats one letter
     * apart in their names, and a reader that confuses them produces a
     * picture that is upside down and sheared, which is recognisably a
     * picture and visibly wrong. See the 16.14 gotchas, where the DIB half
     * of that pair is written down.
     */
    /*
     * **AND THIS DEVICE'S OWN DEPTH, WHICH IS WHAT GetObject SAYS IT
     * IS.** A bitmap's BITMAP structure reports thirty-two bits and
     * `w * 4` bytes a row since 16.15, so the bits a program got out of
     * one with GetBitmapBits - a clipboard file's CF_BITMAP, written by
     * ClipBook Viewer in 17.9 - come back in through here, and were
     * thrown away.
     */
    if (bits == 32 && planes == 1) {
        W16SetBitmapBits((WORD)bm, (LONG)w * h * 4, lpbits);
        return (WORD)bm;
    }

    if (bits != 1) {
        kprintf("gdi: CreateBitmap at %u bits, only monochrome bits are "
                "read - the bitmap is blank\n", (unsigned)bits);
        return (WORD)bm;
    }

    {
        const uint8_t *src = (const uint8_t *)w16_ptr(lpbits);
        struct gdi_obj *o = obj_get(bm, OBJ_BITMAP);
        int stride = ((w + 15) / 16) * 2;       /* padded to a WORD */
        int y, x;

        if (!src || !o) return (WORD)bm;

        for (y = 0; y < h; y++) {
            uint32_t *dst = o->u.bitmap.surf.bits
                          + (uint32_t)y * (uint32_t)o->u.bitmap.surf.pitch;
            const uint8_t *row = src + (uint32_t)y * (uint32_t)stride;

            for (x = 0; x < w; x++) {
                /* The HIGH bit of a byte is the LEFTMOST pixel, and a
                   set bit is WHITE - a monochrome bitmap is a mask read
                   as black on white, not the other way round. */
                int on = (row[x >> 3] >> (7 - (x & 7))) & 1;

                dst[x] = on ? 0xFFFFFFu : 0;
            }
        }
    }

    return (WORD)bm;
}


/* ---- the mapping modes, milestone 16.18 ----------------------------- */

/*
 * **POINT IS DECLARED FIELD FOR FIELD AS THE SDK DECLARES IT**, which
 * is the decision milestone 5 made and which is why these two are a
 * pointer conversion and nothing else: a 1993 program's array of points
 * IS our array of points, two sixteen-bit fields each, and converting
 * them in place is what the API says to do.
 *
 * The count is bounded because it is the program's memory and the
 * program supplies the number. A polygon of sixty thousand points is
 * a program that has miscounted, and walking it would be this kernel
 * writing off the end of a segment on its say-so.
 */
#define MAXPOINTS 1024

BOOL W16LPtoDP(WORD hdc, DWORD lppts, int n)
{
    POINT *pts = (POINT *)w16_ptr(lppts);

    if (!pts || n < 0) return 0;
    if (n > MAXPOINTS) {
        kprintf("gdi: LPtoDP of %d points, %d is the limit\n", n, MAXPOINTS);
        return 0;
    }
    return LPtoDP((HDC)hdc, pts, n);
}

BOOL W16DPtoLP(WORD hdc, DWORD lppts, int n)
{
    POINT *pts = (POINT *)w16_ptr(lppts);

    if (!pts || n < 0) return 0;
    if (n > MAXPOINTS) {
        kprintf("gdi: DPtoLP of %d points, %d is the limit\n", n, MAXPOINTS);
        return 0;
    }
    return DPtoLP((HDC)hdc, pts, n);
}


/* ---- CreateIC, milestone 16.17 ------------------------------------- */

/*
 * **AN INFORMATION CONTEXT IS A DC YOU MAY ASK BUT NOT DRAW ON**, and
 * that is the whole of what it is for: a program that wants to know how
 * wide its text will be on the printer, or how many colours a device
 * has, without the cost of a real device context. `GetDeviceCaps` and
 * `GetTextMetrics` work on one; anything that puts a pixel down does
 * not.
 *
 * **THERE IS NO PRINTER HERE**, so the only device an IC can describe is
 * the screen, and for the screen an IC and a DC are the same object -
 * which is what this returns. A program asking for `"PSCRIPT"` gets the
 * screen's metrics and will lay its page out by them; that is wrong and
 * is BETTER than zero, which is a program that refuses to start. It
 * says which it did.
 *
 * PIFEDIT.EXE asks for one, and it was the second of the two entry
 * points standing between that application and running.
 */
WORD W16CreateIC(DWORD lpdriver, DWORD lpdevice, DWORD lpoutput,
                 DWORD lpinit)
{
    const char *driver = (const char *)w16_ptr(lpdriver);
    const char *device = (const char *)w16_ptr(lpdevice);
    static int told;

    if (prdc_wants(driver, device))
        return (WORD)prdc_create(driver, device,
                                 (const char *)w16_ptr(lpoutput),
                                 w16_ptr(lpinit), 1);

    if (!told) {
        told = 1;
        kprintf("gdi: CreateIC(\"%s\", \"%s\") - there is one device "
                "here and it is the screen\n",
                driver ? driver : "", device ? device : "");
    }

    return (WORD)CreateIC();
}


/* ---- metrics, milestone 16.10 -------------------------------------- */

/*
 * TEXTMETRIC is declared field for field as the SDK declares it and is
 * PACKED to thirty-one bytes, so a 1993 program's structure IS ours and
 * this converts the pointer and nothing else - the same reason RECT and
 * PAINTSTRUCT cost nothing. See gdi.h for how the thirty-one was
 * settled, which was by asking the vendor's compiler rather than by
 * remembering.
 */
BOOL W16GetTextMetrics(WORD hdc, DWORD lptm)
{
    TEXTMETRIC *tm = (TEXTMETRIC *)w16_ptr(lptm);

    if (!tm) return 0;
    return GetTextMetrics((HDC)hdc, tm);
}


/* ---- the DIB reader, milestone 16.14 ------------------------------- */

/*
 * Both of these take two far pointers that are almost always into the
 * same segment and need not be, which is the whole reason the API keeps
 * them apart: WINMINE points lpvBits into the MIDDLE of the resource
 * lpbmi describes, so that one strip of eleven digits can be drawn one
 * digit at a time. Converting them separately is not fussiness.
 */
WORD W16CreateDIBitmap(WORD hdc, DWORD lpbmih, DWORD init,
                       DWORD lpbits, DWORD lpbmi, WORD usage)
{
    const void *hdr  = (const void *)w16_ptr(lpbmih);
    const void *bits = lpbits ? (const void *)w16_ptr(lpbits) : 0;
    const void *bmi  = lpbmi ? (const void *)w16_ptr(lpbmi) : 0;

    WORD r;

    if (!hdr) return 0;
    dib_set_reach(lpbits ? w16_global_reach(lpbits) : 0);
    r = (WORD)CreateDIBitmap((HDC)hdc, hdr, init, bits, bmi, usage);
    dib_set_reach(0);
    return r;
}

int W16SetDIBitsToDevice(WORD hdc, int x, int y, WORD cx, WORD cy,
                         int sx, int sy, WORD start, WORD scans,
                         DWORD lpbits, DWORD lpbmi, WORD usage)
{
    const void *bits = (const void *)w16_ptr(lpbits);
    const void *bmi  = (const void *)w16_ptr(lpbmi);

    int r;

    if (!bits || !bmi) return 0;
    dib_set_reach(w16_global_reach(lpbits));
    r = SetDIBitsToDevice((HDC)hdc, x, y, (int)cx, (int)cy, sx, sy,
                          start, scans, bits, bmi, usage);
    dib_set_reach(0);
    return r;
}


/* ---- what a program asks about an object, milestone 16.15 ---------- */

/*
 * **GetObject HANDS BACK THE STRUCTURE THE OBJECT WAS MADE FROM**, which
 * is why it takes a size: the caller says how many bytes it has room
 * for and GDI writes at most that many. A program that asks for four
 * bytes of a BITMAP gets the type and the width, and that is legal.
 *
 * Wanted by thirteen of the twenty-four - more than any other GDI entry
 * point this kernel did not answer - and what almost all of them want is
 * the BITMAP case: how big is the picture I just loaded. SOL.EXE asks it
 * of every card.
 *
 * **THE LAYOUTS ARE WRITTEN OUT BYTE BY BYTE ON PURPOSE.** These are
 * Win16 structures with Win16 widths and no padding, and there is no
 * native caller for any of them - so declaring a C struct here would be
 * declaring something only this function ever sees, and inviting the
 * compiler to lay it out its own way. The same reasoning TEXTMETRIC
 * needed in 16.10, arrived at from the other direction.
 */
static void put16(uint8_t *p, int off, int v)
{
    p[off]     = (uint8_t)(v & 0xFF);
    p[off + 1] = (uint8_t)((v >> 8) & 0xFF);
}

static void put32(uint8_t *p, int off, DWORD v)
{
    p[off]     = (uint8_t)(v & 0xFF);
    p[off + 1] = (uint8_t)((v >> 8) & 0xFF);
    p[off + 2] = (uint8_t)((v >> 16) & 0xFF);
    p[off + 3] = (uint8_t)((v >> 24) & 0xFF);
}

/* A monochrome bitmap's row: one bit a pixel, padded to a word. */
static int mono_stride(int w)
{
    return ((w + 15) / 16) * 2;
}

int W16GetObject(WORD obj, int count, DWORD lpbuf)
{
    uint8_t *out = (uint8_t *)w16_ptr(lpbuf);
    uint8_t tmp[64];
    int have = 0, i;

    if (!out || count <= 0) return 0;

    for (i = 0; i < (int)sizeof(tmp); i++) tmp[i] = 0;

    switch (gdi_object_kind((HGDIOBJ)obj)) {
    case GDIK_BITMAP: {
        /*
         * BITMAP: type, width, height, bytes per row, planes, bits per
         * pixel, then a far pointer to the bits - which is NULL here and
         * was NULL on a real Windows too for anything but a
         * CreateBitmap'd one, because GDI did not promise a program
         * access to a device bitmap's memory.
         */
        int w = 0, h = 0;

        struct gdi_obj *bo = obj_get((HGDIOBJ)obj, OBJ_BITMAP);
        int mono = bo && bo->u.bitmap.mono;

        gdi_bitmap_size((HBITMAP)obj, &w, &h);
        put16(tmp, 0, 0);               /* bmType, always zero */
        put16(tmp, 2, w);
        put16(tmp, 4, h);
        /* Every colour surface here is 32bpp; a monochrome bitmap is one
           bit a pixel on any device - see mono_stride. */
        put16(tmp, 6, mono ? mono_stride(w) : w * 4);
        tmp[8] = 1;                     /* bmPlanes */
        tmp[9] = (uint8_t)(mono ? 1 : 32);  /* bmBitsPixel */
        put32(tmp, 10, 0);              /* bmBits */
        have = 14;
        break;
    }

    case GDIK_PEN: {
        int style = 0, width = 0;
        COLORREF colour = 0;

        gdi_pen_of((HPEN)obj, &style, &width, &colour);
        put16(tmp, 0, style);           /* lopnStyle */
        put16(tmp, 2, width);           /* lopnWidth, a POINT */
        put16(tmp, 4, 0);
        put32(tmp, 6, colour);          /* lopnColor */
        have = 10;
        break;
    }

    case GDIK_BRUSH: {
        int style = 0, hatch = 0;
        COLORREF colour = 0;

        gdi_brush_of((HBRUSH)obj, &style, &hatch, &colour);
        put16(tmp, 0, style);           /* lbStyle */
        put32(tmp, 2, colour);          /* lbColor */
        put16(tmp, 6, hatch);           /* lbHatch */
        have = 8;
        break;
    }

    case GDIK_FONT: {
        /*
         * The LOGFONT the object was made from, which is what 3.1 handed
         * back - the request, not the realization. For the system font
         * that is its own height and weight with no face name: it is a
         * recreation, and naming it after a typeface this project does
         * not ship would be the one thing decision 9 forbids.
         */
        LOGFONT16 lf;
        int k;

        if (!gdi_font_logfont((HFONT)obj, &lf)) return 0;
        for (k = 0; k < (int)sizeof(lf) && k < (int)sizeof tmp; k++)
            tmp[k] = ((const uint8_t *)&lf)[k];
        have = 50;
        break;
    }

    default:
        return 0;
    }

    if (count > have) count = have;
    for (i = 0; i < count; i++) out[i] = tmp[i];
    return count;
}

/* ---- and the one GDI call that calls the program back -------------- */

/*
 * **LineDDA IS GDI ASKING THE PROGRAM WHAT TO DO WITH EACH PIXEL**, and
 * it is the only entry point in the module that does. It draws nothing:
 * it walks the line and calls a callback with every point on it, which
 * is how a program of the era drew a line in something GDI had no pen
 * for - a rubber band down a scroll bar, a dotted marquee, a card
 * sliding across the table.
 *
 * SOL.EXE uses it for exactly that last one, which is why it is here.
 *
 * The callback is 16-bit code entered from the kernel, so it is the same
 * shape as a window procedure and goes through the same door -
 * `win16_call`, with the arguments already in PASCAL order. **A
 * MakeProcInstance thunk is a pass-through here** for the reason 16.8
 * records, so the far address a program hands over is the one to enter.
 *
 * Bresenham rather than a true DDA, because the name is about the
 * interface rather than the arithmetic: what a caller is promised is
 * every point on the line, once each, in order from the first to the
 * last, and integer error accumulation is the way to deliver that
 * without a division per pixel.
 */
int W16LineDDA(int x1, int y1, int x2, int y2, DWORD proc, DWORD data)
{
    int dx = x2 - x1, dy = y2 - y1;
    int sx = dx < 0 ? -1 : 1, sy = dy < 0 ? -1 : 1;
    int err, x = x1, y = y1, n, i;

    if (!proc) return 0;

    if (dx < 0) dx = -dx;
    if (dy < 0) dy = -dy;

    n = (dx > dy ? dx : dy);
    err = dx - dy;

    /*
     * **THE LAST POINT IS NOT VISITED**, which is documented and is not
     * an off-by-one: LineDDA covers the line the way LineTo draws it,
     * and LineTo leaves the endpoint for the next segment to draw. A
     * caller joining two lines would otherwise get the corner twice.
     */
    for (i = 0; i <= n; i++) {
        WORD args[4];

        if (i == n && (x2 != x1 || y2 != y1)) break;

        args[0] = (WORD)(int16_t)x;
        args[1] = (WORD)(int16_t)y;
        /* A DWORD is pushed high word first, so that its low half ends up
           at the lower address - the same packing win16_wndproc uses for
           an LPARAM, and the half of this that was written backwards. */
        args[2] = (WORD)((data >> 16) & 0xFFFF);
        args[3] = (WORD)(data & 0xFFFF);
        win16_call(proc, args, 4);

        if (x == x2 && y == y2) break;
        {
            int e2 = err * 2;

            if (e2 > -dy) { err -= dy; x += sx; }
            if (e2 <  dx) { err += dx; y += sy; }
        }
    }
    return 1;
}

/* ---- the small ones, which are pointers and nothing else ----------- */

BOOL W16RectVisible(WORD hdc, DWORD lprc)
{
    const RECT *rc = (const RECT *)w16_ptr(lprc);

    if (!rc) return 0;
    return RectVisible((HDC)hdc, rc);
}

/* ---- regions, milestone 16.22 -------------------------------------- */

WORD W16CreateRectRgnIndirect(DWORD lprc)
{
    const RECT *rc = (const RECT *)w16_ptr(lprc);

    return rc ? (WORD)CreateRectRgnIndirect(rc) : 0;
}

/*
 * **AN ARRAY OF POINTS IS COPIED RATHER THAN CAST**, and the reason is
 * not the layout - POINT is two 16-bit fields here and in 1993, so a
 * cast would be correct. It is the LENGTH: a far pointer names a
 * selector, `w16_ptr` answers where it starts, and nothing in that
 * answer says how far the segment reaches. A polygon of ten thousand
 * points would be read straight off the end of the program's own
 * memory.
 *
 * So the count is bounded here, once, and the bound is announced. That
 * is the same rule `_lread` follows in dosfs.c - what a selector
 * describes is what may be read - and a polygon is the first caller
 * since to hand over a count rather than a structure.
 */
#define W16_POLY_MAX  1024

static const POINT *poly_in(DWORD lppt, int n, const char *who)
{
    const POINT *pts = (const POINT *)w16_ptr(lppt);

    if (!pts) {
        kprintf("gdi: %s with an unreachable point array\n", who);
        return NULL;
    }
    if (n < 0 || n > W16_POLY_MAX) {
        kprintf("gdi: %s with %d points, past the %d this reads\n",
                who, n, W16_POLY_MAX);
        return NULL;
    }
    return pts;
}

WORD W16CreatePolygonRgn(DWORD lppt, int n, int mode)
{
    const POINT *pts = poly_in(lppt, n, "CreatePolygonRgn");

    return pts ? (WORD)CreatePolygonRgn(pts, n, mode) : 0;
}

BOOL W16Polygon(WORD hdc, DWORD lppt, int n)
{
    const POINT *pts = poly_in(lppt, n, "Polygon");

    return pts ? Polygon((HDC)hdc, pts, n) : 0;
}

BOOL W16Polyline(WORD hdc, DWORD lppt, int n)
{
    const POINT *pts = poly_in(lppt, n, "Polyline");

    return pts ? Polyline((HDC)hdc, pts, n) : 0;
}

BOOL W16RectInRegion(WORD hrgn, DWORD lprc)
{
    const RECT *rc = (const RECT *)w16_ptr(lprc);

    return rc ? RectInRegion((HRGN)hrgn, rc) : 0;
}

int W16GetRgnBox(WORD hrgn, DWORD lprc)
{
    RECT *rc = (RECT *)w16_ptr(lprc);

    return rc ? GetRgnBox((HRGN)hrgn, rc) : RGN_ERROR;
}

int W16SetDIBits(WORD hdc, WORD hbm, WORD start, WORD lines,
                 DWORD lpbits, DWORD lpbmi, WORD usage)
{
    const void *bits = w16_ptr(lpbits);
    const void *bmi  = w16_ptr(lpbmi);

    if (!bits || !bmi) {
        kprintf("gdi: SetDIBits with an unreachable buffer\n");
        return 0;
    }
    return SetDIBits((HDC)hdc, (HBITMAP)hbm, start, lines, bits, bmi, usage);
}

int W16GetDIBits(WORD hdc, WORD hbm, WORD start, WORD lines,
                 DWORD lpbits, DWORD lpbmi, WORD usage)
{
    void *bmi = w16_ptr(lpbmi);

    if (!bmi) {
        kprintf("gdi: GetDIBits with an unreachable header\n");
        return 0;
    }
    /*
     * **NO MORE ROWS THAN THE SELECTOR HAS ROOM FOR.** The kernel writes
     * the pixels, so the processor's segment limit does not stop it: a
     * caller whose header and buffer disagree would otherwise have the
     * kernel write past the block into whatever is next - which is how
     * PowerPoint's save took the machine down.
     */
    if (lpbits) {
        const uint8_t *hb = (const uint8_t *)bmi;
        uint32_t w = (uint32_t)(hb[4] | (hb[5] << 8)), bpp, stride, room;
        uint32_t limit = ldt_limit((uint16_t)(lpbits >> 16));
        uint16_t off = (uint16_t)lpbits;

        bpp = hb[0] == 12 ? (uint32_t)(hb[10] | (hb[11] << 8))
                          : (uint32_t)(hb[14] | (hb[15] << 8));
        stride = ((w * bpp + 31u) / 32u) * 4u;
        room = off <= limit ? limit - off + 1 : 0;
        if (stride && (uint32_t)lines * stride > room) {
            kprintf("gdi: GetDIBits asked for %u rows of %u bytes into %u, "
                    "%u given\n", (uint32_t)lines, stride, room,
                    room / stride);
            lines = (WORD)(room / stride);
        }
    }
    /* A null buffer is the DESCRIBE call and is not an error - see
       dib.c - so it is passed through rather than refused. */
    return GetDIBits((HDC)hdc, (HBITMAP)hbm, start, lines,
                     lpbits ? w16_ptr(lpbits) : NULL, bmi, usage);
}

/* ------------------------------------------------------------------ */
/* Milestone 16.25: metafiles and palettes across the boundary         */
/* ------------------------------------------------------------------ */

/*
 * **A NULL FILENAME IS A MEMORY METAFILE**, which is the ordinary case:
 * PBRUSH and PACKAGER record one to hand to a container or put on the
 * clipboard, and neither wants a file. A name is the other form and it
 * is the one the SDK documents second.
 */
WORD W16CreateMetaFile(DWORD lpname)
{
    const char *path = (const char *)w16_ptr(lpname);

    return (WORD)CreateMetaFile(path);
}

WORD W16GetMetaFile(DWORD lpname)
{
    const char *path = (const char *)w16_ptr(lpname);

    if (!path) return 0;
    return (WORD)GetMetaFile(path);
}

WORD W16CopyMetaFile(WORD src, DWORD lpname)
{
    const char *path = (const char *)w16_ptr(lpname);

    return (WORD)CopyMetaFile((HMETAFILE)src, path);
}

/*
 * **THE BITS ARRIVE IN A GLOBAL BLOCK AND LEAVE IN ONE**, which is what
 * makes these two the clipboard's door: CF_METAFILEPICT holds a handle,
 * and a program that took one off the clipboard has a global block
 * rather than a metafile.
 *
 * **SetMetaFileBits TAKES OWNERSHIP OF NOTHING**, which is the part
 * worth saying: the words are copied out, so the caller's block is
 * still the caller's. Windows consumed the handle - the metafile WAS
 * the block - and here they are separate objects, which 16.17's HDROP
 * note is the precedent for: a program cannot look inside either, so
 * what one IS is ours to choose.
 *
 * GetMetaFileBits is the other direction and the one where ownership
 * does move: the block is the caller's to free, or to put on the
 * clipboard and never free, exactly as 16.10's rule has it.
 */
WORD W16SetMetaFileBits(WORD hglobal)
{
    const uint16_t *w = (const uint16_t *)w16_ptr(W16GlobalLock(hglobal));
    DWORD bytes = W16GlobalSize(hglobal);

    if (!w || bytes < 18) return 0;
    return (WORD)meta_from_bits(w, bytes / 2);
}

WORD W16GetMetaFileBits(WORD hmf)
{
    uint32_t words = 0;
    const uint16_t *src = meta_bits((HMETAFILE)hmf, &words);
    WORD h;
    uint16_t *dst;
    uint32_t i;

    if (!src || !words) return 0;
    h = W16GlobalAlloc(0, words * 2);
    if (!h) return 0;

    dst = (uint16_t *)w16_ptr(W16GlobalLock(h));
    if (!dst) { W16GlobalFree(h); return 0; }
    for (i = 0; i < words; i++) dst[i] = src[i];
    return h;
}

/*
 * **THE CALLBACK IS HANDED A HANDLE TABLE AND A RECORD IT CAN REACH**,
 * which is the whole of what this entry point costs: both live in this
 * kernel's own memory, and 16-bit code needs a SELECTOR. So both are
 * built in Win16 global blocks and freed afterwards - the same answer
 * EnumFontFamilies got in 16.15, and what Windows itself did with them.
 *
 * The record block is sized once from `mtMaxRecord`, which is what that
 * header field is FOR: a caller walking a metafile needs to know how
 * big the largest record is before it meets one.
 */
struct metaenum {
    DWORD proc;
    WORD  htable, hrec;
    DWORD lpht, lprec;
    int   nobj;
    int   stopped;
};

BOOL W16EnumMetaFile(WORD hdc, WORD hmf, DWORD proc, DWORD lp)
{
    struct win16_ctx c;
    struct metaenum e;
    uint32_t words = 0, maxrec, off;
    const uint16_t *bits = meta_bits((HMETAFILE)hmf, &words);
    BOOL ok = 1;

    if (!bits || !proc || !win16_context(&c)) return 0;

    e.nobj = (int)meta_objects((HMETAFILE)hmf);
    if (e.nobj < 1) e.nobj = 1;
    maxrec = meta_maxrecord((HMETAFILE)hmf);
    if (maxrec < 3) maxrec = 3;

    e.htable = W16GlobalAlloc(0x0040 /* GMEM_ZEROINIT */,
                              (DWORD)e.nobj * 2);
    e.hrec   = W16GlobalAlloc(0, maxrec * 2);
    if (!e.htable || !e.hrec) {
        if (e.htable) W16GlobalFree(e.htable);
        if (e.hrec)   W16GlobalFree(e.hrec);
        return 0;
    }
    e.lpht  = W16GlobalLock(e.htable);
    e.lprec = W16GlobalLock(e.hrec);

    for (off = meta_first((HMETAFILE)hmf); off;
         off = meta_next((HMETAFILE)hmf, off)) {
        uint16_t *rec = (uint16_t *)w16_ptr(e.lprec);
        const uint16_t *src = bits + off;
        uint32_t size = (uint32_t)src[0] | ((uint32_t)src[1] << 16);
        uint32_t i;
        WORD args[8];

        if (!rec || size < 3 || size > maxrec) break;
        for (i = 0; i < size; i++) rec[i] = src[i];

        args[0] = hdc;
        args[1] = (WORD)(e.lpht >> 16);
        args[2] = (WORD)e.lpht;
        args[3] = (WORD)(e.lprec >> 16);
        args[4] = (WORD)e.lprec;
        args[5] = (WORD)e.nobj;
        args[6] = (WORD)((lp >> 16) & 0xFFFF);
        args[7] = (WORD)(lp & 0xFFFF);

        if (!(WORD)win16_call_on(proc, c.ss, c.sp, c.ds, args, 8)) {
            ok = 0;                 /* the callback asked to stop */
            break;
        }
    }

    W16GlobalFree(e.hrec);
    W16GlobalFree(e.htable);
    return ok;
}

/*
 * One record, against the caller's OWN handle table - which is what
 * makes this different from PlayMetaFile and is why the player takes a
 * table rather than keeping one. A program walking a metafile with
 * EnumMetaFile and playing the records it likes is holding the object
 * state itself, between calls.
 */
void W16PlayMetaFileRecord(WORD hdc, DWORD lpht, DWORD lpmr, WORD nobj)
{
    HGDIOBJ *table = (HGDIOBJ *)w16_ptr(lpht);
    const uint16_t *rec = (const uint16_t *)w16_ptr(lpmr);

    if (!table || !rec || !nobj) return;
    meta_play_record((HDC)hdc, table, (int)nobj, rec);
}

/* ---- palettes ------------------------------------------------------ */

WORD W16CreatePalette(DWORD lppal)
{
    const LOGPALETTE16 *pal = (const LOGPALETTE16 *)w16_ptr(lppal);

    if (!pal) return 0;
    return (WORD)CreatePalette(pal);
}

WORD W16GetPaletteEntries(WORD pal, WORD start, WORD n, DWORD lpout)
{
    PALETTEENTRY *out = (PALETTEENTRY *)w16_ptr(lpout);

    return (WORD)GetPaletteEntries((HPALETTE)pal, start, n, out);
}

WORD W16SetPaletteEntries(WORD pal, WORD start, WORD n, DWORD lpin)
{
    const PALETTEENTRY *in = (const PALETTEENTRY *)w16_ptr(lpin);

    if (!in) return 0;
    return (WORD)SetPaletteEntries((HPALETTE)pal, start, n, in);
}

WORD W16GetSystemPaletteEntries(WORD hdc, WORD start, WORD n, DWORD lpout)
{
    PALETTEENTRY *out = (PALETTEENTRY *)w16_ptr(lpout);

    return (WORD)GetSystemPaletteEntries((HDC)hdc, start, n, out);
}

/*
 * A DIB straight onto the device with a stretch. Wanted by five of the
 * twenty-four - and, as it turned out, by a metafile record rather than
 * by any of them: META_STRETCHDIB is how a recorded picture carries a
 * photograph. See StretchDIBits in dib.c.
 */
int W16StretchDIBits(WORD hdc, int xd, int yd, int wd, int hd,
                     int xs, int ys, int ws, int hs,
                     DWORD lpbits, DWORD lpbmi, WORD usage, DWORD rop)
{
    const void *bits = w16_ptr(lpbits);
    const void *bmi = w16_ptr(lpbmi);

    int r;

    if (!bmi) return 0;
    dib_set_reach(lpbits ? w16_global_reach(lpbits) : 0);
    r = StretchDIBits((HDC)hdc, xd, yd, wd, hd, xs, ys, ws, hs,
                      bits, bmi, usage, rop);
    dib_set_reach(0);
    return r;
}

/* ---- the two font questions TERMINAL asks, milestone 16.26 --------- */

/*
 * **EnumFonts IS EnumFontFamilies WITH ONE ARGUMENT MEANING SOMETHING
 * ELSE.** Both walk the same list and call back with the same four
 * arguments; what differs is the second one. EnumFontFamilies takes a
 * FAMILY and enumerates every font in it. EnumFonts takes a FACE NAME,
 * and a NULL means "one font from each family" rather than "every
 * font".
 *
 * With one face at one size that difference has nothing to bite on, so
 * this forwards - and the forward is written out rather than the two
 * being given one spec line, because they are two entry points with
 * two ordinals and a program that imports both is entitled to have
 * both resolve.
 */
int W16EnumFonts(WORD hdc, DWORD lpszFace, DWORD proc, DWORD data)
{
    return W16EnumFontFamilies(hdc, lpszFace, proc, data);
}

/*
 * **GetTextFace RETURNS A LENGTH THAT EXCLUDES THE TERMINATOR**, which
 * is the opposite sense from RegQueryValue in 16.23 and the same as
 * GetClassName in 16.24 - and the reason to say so here is that the two
 * conventions sit four entry points apart in this kernel and a caller
 * sizing a buffer from the wrong one is off by one in the direction
 * that overruns.
 *
 * With a NULL buffer it answers the length that WOULD be needed,
 * including the terminator, which is how a program asks before it
 * allocates.
 */
int W16GetTextFace(WORD hdc, int count, DWORD lpFace)
{
    const char *NAME = gdi_face_name((HDC)hdc);
    char *out = (char *)w16_ptr(lpFace);
    int n = 0;
    int i;

    while (NAME[n]) n++;

    if (!out || count <= 0) return n + 1;

    for (i = 0; i < n && i < count - 1; i++) out[i] = NAME[i];
    out[i] = 0;
    return i;
}


/* ---- the bitmap's bits, milestone 16.33 ---------------------------- */

/*
 * **GetBitmapBits AND SetBitmapBits ARE WHAT MAKE A BITMAP'S PIXELS
 * REACHABLE FROM A PROGRAM**, and the D in DDB is the whole of what they
 * promise: the bytes are the DEVICE's own format, whatever that is. A
 * program that wants a format it can reason about asks for a DIB.
 *
 * So there is nothing to choose here, because `GetObject` chose it in
 * 16.15: it reports `bmWidthBytes = w * 4` and `bmBitsPixel = 32`,
 * because that is what this kernel's surfaces are. These two copy those
 * bytes out and back, row by row - the ROW is what has to be copied
 * separately, because a surface's pitch is its own and need not be its
 * width.
 *
 * **A DDB'S ROWS RUN TOP TO BOTTOM**, which is the other half of the
 * pair 16.18 recorded: a DIB's run bottom to top and pad to four bytes,
 * and confusing the two produces a picture that is upside down and
 * sheared. Here the padding question does not arise - four bytes a pixel
 * is already a multiple of the word Windows required.
 *
 * PBRUSH.DLL, which calls itself the Virtual bitmap manager, uses the
 * pair to move a band of a picture larger than one bitmap into another,
 * and does not look at a byte in between. What it needs is that the two
 * round-trip and that the count agrees with what GetObject said, which
 * is what the self-check asserts.
 */
static uint32_t bitmap_bytes(struct gdi_obj *o)
{
    if (o->u.bitmap.mono)
        return (uint32_t)mono_stride(o->u.bitmap.surf.w)
             * (uint32_t)o->u.bitmap.surf.h;
    return (uint32_t)o->u.bitmap.surf.w * 4u * (uint32_t)o->u.bitmap.surf.h;
}

/*
 * **A MONOCHROME BITMAP'S BITS, ONE A PIXEL.** Device-dependent means the
 * device's format for a COLOUR bitmap, and this kernel's is 32 bits; a
 * monochrome bitmap - one plane, one bit, which is what CreateBitmap
 * makes and what a glyph is rendered into - has one format on every
 * device: rows top to bottom, padded to a word, the high bit leftmost and
 * a set bit white. These reported and copied 32 bits a pixel for one too,
 * so Acrobat, sizing its buffer from the bitmap it made, had thirty-two
 * times as many bytes written into its stack as it had room for.
 */
static void mono_get(struct gdi_obj *o, uint8_t *out, uint32_t n)
{
    int w = o->u.bitmap.surf.w, stride = mono_stride(w), x, y;
    uint32_t i;

    for (i = 0; i < n; i++) out[i] = 0;
    for (y = 0; (uint32_t)(y * stride) < n && y < o->u.bitmap.surf.h; y++) {
        const uint32_t *row = o->u.bitmap.surf.bits
                            + (uint32_t)y * (uint32_t)o->u.bitmap.surf.pitch;

        for (x = 0; x < w; x++) {
            uint32_t at = (uint32_t)(y * stride + x / 8);

            if (at >= n) break;
            if (row[x] & 0x00FFFFFFu) out[at] |= (uint8_t)(0x80 >> (x & 7));
        }
    }
}

static void mono_set(struct gdi_obj *o, const uint8_t *in, uint32_t n)
{
    int w = o->u.bitmap.surf.w, stride = mono_stride(w), x, y;

    for (y = 0; (uint32_t)(y * stride) < n && y < o->u.bitmap.surf.h; y++) {
        uint32_t *row = o->u.bitmap.surf.bits
                      + (uint32_t)y * (uint32_t)o->u.bitmap.surf.pitch;

        for (x = 0; x < w; x++) {
            uint32_t at = (uint32_t)(y * stride + x / 8);

            if (at >= n) break;
            row[x] = (in[at] & (0x80 >> (x & 7))) ? 0x00FFFFFFu : 0;
        }
    }
}

/*
 * **A COUNT AND A FAR POINTER ARE BOUNDED BY THE SELECTOR, NOT BY THE
 * COUNT.** A selector describes at most 64K - 16.5 - so a caller asking
 * for more than there is room for past the offset is asking this kernel
 * to write into whatever follows. The count is clamped to the bitmap and
 * to the segment, and what is returned is what was actually copied,
 * which is what the documentation says the answer is.
 */
/*
 * **THE ROOM IS THE SELECTOR'S LIMIT, NOT 64K.** A global block past 64K
 * is one run of memory whose every selector's limit reaches the block's
 * end, so a count that runs past the first 64K is answered whole: Acrobat
 * 2.0's installer copies its 266 by 68 banner out with GetBitmapBits into
 * a 72,352-byte block and back with SetBitmapBits, and with a 64K cap the
 * last six rows came back as whatever the new bitmap held.
 */
static uint32_t bits_room(DWORD lpbits, uint32_t want)
{
    uint32_t off = (uint32_t)(lpbits & 0xFFFFu);
    uint32_t lim = ldt_limit((uint16_t)(lpbits >> 16));
    uint32_t room = (off <= lim) ? lim + 1u - off : 0;

    return (want > room) ? room : want;
}

/*
 * The copy itself, into or out of ROOM bytes of flat memory: the Win16
 * entry points below bound it by the selector, and Win32s's by the
 * program's region - see w32gdi.c, where a bitmap is routinely larger
 * than any one segment could describe.
 */
LONG gdi_get_bitmap_bits(WORD hbm, LONG count, void *buf, uint32_t room)
{
    struct gdi_obj *o = obj_get((HGDIOBJ)hbm, OBJ_BITMAP);
    uint8_t *out = (uint8_t *)buf;
    uint32_t n, rowbytes, y;

    if (!o || !out || count <= 0) return 0;

    rowbytes = (uint32_t)o->u.bitmap.surf.w * 4u;
    n = bitmap_bytes(o);
    if ((uint32_t)count < n) n = (uint32_t)count;
    if (n > room) n = room;
    if (!rowbytes) return 0;
    if (o->u.bitmap.mono) {
        mono_get(o, out, n);
        return (LONG)n;
    }

    for (y = 0; y * rowbytes < n; y++) {
        const uint32_t *src = o->u.bitmap.surf.bits
                            + (uint32_t)y * (uint32_t)o->u.bitmap.surf.pitch;
        uint32_t at = y * rowbytes;
        uint32_t len = rowbytes;
        uint32_t i;

        if (at + len > n) len = n - at;
        for (i = 0; i < len; i++)
            out[at + i] = (uint8_t)(src[i / 4] >> ((i % 4) * 8));
    }
    return (LONG)n;
}

LONG W16GetBitmapBits(WORD hbm, LONG count, DWORD lpbits)
{
    void *out = w16_ptr(lpbits);

    if (!out || count <= 0) return 0;
    return gdi_get_bitmap_bits(hbm, count, out, bits_room(lpbits, (uint32_t)count));
}

LONG gdi_set_bitmap_bits(WORD hbm, LONG count, const void *buf, uint32_t room)
{
    struct gdi_obj *o = obj_get((HGDIOBJ)hbm, OBJ_BITMAP);
    const uint8_t *in = (const uint8_t *)buf;
    uint32_t n, rowbytes, y;

    if (!o || !in || count <= 0) return 0;

    rowbytes = (uint32_t)o->u.bitmap.surf.w * 4u;
    n = bitmap_bytes(o);
    if ((uint32_t)count < n) n = (uint32_t)count;
    if (n > room) n = room;
    if (!rowbytes) return 0;
    if (o->u.bitmap.mono) {
        mono_set(o, in, n);
        return (LONG)n;
    }

    for (y = 0; y * rowbytes < n; y++) {
        uint32_t *dst = o->u.bitmap.surf.bits
                      + (uint32_t)y * (uint32_t)o->u.bitmap.surf.pitch;
        uint32_t at = y * rowbytes;
        uint32_t len = rowbytes;
        uint32_t i;

        if (at + len > n) len = n - at;
        for (i = 0; i < len; i++) {
            uint32_t sh = (i % 4) * 8;

            dst[i / 4] = (dst[i / 4] & ~(0xFFu << sh))
                       | ((uint32_t)in[at + i] << sh);
        }
    }
    return (LONG)n;
}

LONG W16SetBitmapBits(WORD hbm, LONG count, DWORD lpbits)
{
    const void *in = w16_ptr(lpbits);

    if (!in || count <= 0) return 0;
    return gdi_set_bitmap_bits(hbm, count, in, bits_room(lpbits, (uint32_t)count));
}

/*
 * **SetBitmapDimension IS PURE STORAGE**, and that is not a shortcut: it
 * records how big the picture is MEANT to be in tenths of a millimetre,
 * for a program that will print it or paste it somewhere with a physical
 * size. GDI never drew with it. A program sets it and reads it back, so
 * keeping it and answering with the previous value is the whole of the
 * contract.
 */
DWORD W16SetBitmapDimension(WORD hbm, int x, int y)
{
    struct gdi_obj *o = obj_get((HGDIOBJ)hbm, OBJ_BITMAP);
    DWORD prev;

    if (!o) return 0;

    prev = (DWORD)((uint16_t)o->u.bitmap.dim_x
                   | ((uint32_t)(uint16_t)o->u.bitmap.dim_y << 16));
    o->u.bitmap.dim_x = (int16_t)x;
    o->u.bitmap.dim_y = (int16_t)y;
    return prev;
}

DWORD W16GetBitmapDimension(WORD hbm)
{
    struct gdi_obj *o = obj_get((HGDIOBJ)hbm, OBJ_BITMAP);

    if (!o) return 0;
    return (DWORD)((uint16_t)o->u.bitmap.dim_x
                   | ((uint32_t)(uint16_t)o->u.bitmap.dim_y << 16));
}

/*
 * The brush origin, whose setter has been here since the pattern brush
 * was. A DWORD of two words, which is what SetBrushOrg answers with.
 */
DWORD W16GetBrushOrg(WORD hdc)
{
    return GetBrushOrg((HDC)hdc);
}

/*
 * **UpdateColors HAS NOTHING TO DO, AND THAT IS THE TRUE ANSWER.** It
 * exists to repaint a window's pixels through a changed system palette
 * without redrawing them, and 16.25 settled that nothing here realizes a
 * palette because every colour asked for is already available - this
 * kernel paints 3.x's sixteen measured colours into a truecolour buffer,
 * exactly as a period SVGA driver did, and such a driver realized
 * nothing either. A palette that never changes cannot leave stale
 * pixels behind.
 */
int W16UpdateColors(WORD hdc)
{
    (void)hdc;
    return 0;
}

/*
 * **THERE ARE NO ABC WIDTHS HERE, AND SAYING SO IS BETTER THAN
 * INVENTING THEM.** A and C are the bearings either side of the ink and
 * B is the ink itself; they exist for outline fonts, where a glyph may
 * lean outside its advance. The system font is a bitmap in a cell -
 * "Fidelity: measured" - so every glyph's ink IS its advance, and the
 * honest answer is A = 0, B = the advance, C = 0.
 *
 * That is not the same as refusing: a program laying text out with these
 * gets the same answer GetCharWidth gives it, which is the one this
 * kernel will actually draw with. PBRUSH.EXE asks once, for its text
 * tool.
 */
int W16GetCharABCWidths(WORD hdc, WORD first, WORD last, DWORD lpabc)
{
    uint8_t *out = (uint8_t *)w16_ptr(lpabc);
    static int told;
    int c;

    if (!out || last < first) return 0;

    if (!told) {
        told = 1;
        kprintf("gdi: GetCharABCWidths - the system font is a bitmap in a "
                "cell, so every glyph's B is its advance and A and C are "
                "zero\n");
    }

    /* An outline face has real bearings, which is what the call is for:
       a TrueType glyph may lean outside its advance. */
    for (c = (int)first; c <= (int)last; c++) {
        int adv = font_char_width((char)c), a = 0, b = adv, cw = 0;
        int at = (c - (int)first) * 6;      /* an ABC is three words */

        gdi_char_metrics((HDC)hdc, (uint8_t)c, &adv, &a, &b, &cw);
        out[at + 0] = (uint8_t)(a & 0xFF);                  /* abcA  */
        out[at + 1] = (uint8_t)((a >> 8) & 0xFF);
        out[at + 2] = (uint8_t)(b & 0xFF);                  /* abcB  */
        out[at + 3] = (uint8_t)((b >> 8) & 0xFF);
        out[at + 4] = (uint8_t)(cw & 0xFF);                 /* abcC  */
        out[at + 5] = (uint8_t)((cw >> 8) & 0xFF);
    }
    return 1;
}


/*
 * **EnumObjects ASKS THE DEVICE WHAT PENS AND BRUSHES IT HAS**, which is
 * how a program of the era built a line-style or a pattern menu without
 * knowing what it was drawing on. PBRUSH.EXE is the only one of the
 * twenty-four that asks, and it asks once.
 *
 * What is enumerated is the STYLES, because on a colour device the
 * colour is the caller's to choose and only the styles are the device's.
 * VGA.DRV's GDIINFO says eighty pens, which is five styles in each of
 * its sixteen colours; this enumerates the styles alone, because here
 * every colour is available to any pen and none is a separate object.
 *
 * **THE CALLBACK RUNS ON THE CALLER'S STACK WITH THE CALLER'S DS**,
 * which is 16.19's rule, met again by 16.24 twice and now a fourth time.
 * And the structure is built in a REAL WIN16 GLOBAL BLOCK, because it
 * goes OUT to 16-bit code rather than coming in - the thing 16.15 had to
 * do for EnumFontFamilies and which Windows itself did with the same
 * memory.
 */
#define OBJ_PEN_ENUM    1
#define OBJ_BRUSH_ENUM  2

int W16EnumObjects(WORD hdc, int kind, DWORD proc, DWORD data)
{
    struct win16_ctx c;
    WORD sel, args[4];
    uint8_t *block;
    int n, i, rc = 1;

    (void)hdc;
    if (!proc) return 0;
    if (!win16_context(&c)) return 0;

    /* Ten bytes is a LOGPEN and eight a LOGBRUSH; one block does both. */
    sel = W16GlobalAlloc(0x0040 /* GMEM_ZEROINIT */, 16);
    if (!sel) return 0;
    block = (uint8_t *)w16_ptr((DWORD)sel << 16);
    if (!block) { W16GlobalFree(sel); return 0; }

    /*
     * **A FAR POINTER IS TWO WORDS, AND THE SEGMENT GOES FIRST.** This
     * pushed the selector and not the offset, which left the callback's
     * frame one word short of what its prologue expects - so its
     * `les bx,[bp+0xa]` loaded a selector out of the data that followed
     * and took a general protection fault three instructions in. The
     * same shape EnumFontFamilies has next door, and the reason to write
     * the comment here is that the two words look like one argument.
     */
    args[0] = sel;                              /* the structure's segment */
    args[1] = 0;                                /* and its offset          */
    args[2] = (WORD)((data >> 16) & 0xFFFF);
    args[3] = (WORD)(data & 0xFFFF);

    n = (kind == OBJ_PEN_ENUM) ? (int)(sizeof PENS / sizeof PENS[0])
      : (kind == OBJ_BRUSH_ENUM) ? 2 + (int)(sizeof HATCHES / sizeof HATCHES[0])
      : 0;

    if (!n) {
        kprintf("gdi: EnumObjects(%d) - only pens and brushes are objects "
                "a device has\n", kind);
        W16GlobalFree(sel);
        return 0;
    }

    for (i = 0; i < n && rc; i++) {
        int j;

        for (j = 0; j < 16; j++) block[j] = 0;

        if (kind == OBJ_PEN_ENUM) {
            put16(block, 0, (int)PENS[i]);      /* lopnStyle           */
            put16(block, 2, 1);                 /* lopnWidth, a POINT  */
            put16(block, 4, 0);
            put32(block, 6, 0);                 /* lopnColor, black    */
        } else if (i == 0) {
            put16(block, 0, BS_SOLID);
            put32(block, 2, 0);
            put16(block, 6, 0);
        } else if (i == 1) {
            put16(block, 0, BS_HOLLOW);
            put32(block, 2, 0);
            put16(block, 6, 0);
        } else {
            put16(block, 0, BS_HATCHED);
            put32(block, 2, 0);
            put16(block, 6, (int)HATCHES[i - 2]);
        }

        /* Zero from the callback stops the walk, which is the opposite
           sense from the window enumerations next door - and is what the
           documentation says for this one. */
        rc = (int)(int16_t)win16_call_on(proc, c.ss, c.sp, c.ds, args, 4);
    }

    W16GlobalFree(sel);
    return rc;
}

/*
 * **CreateBitmapIndirect IS CreateBitmap WITH ITS ARGUMENTS ALREADY
 * WRITTEN DOWN**, and it calls the same handler rather than having a
 * conversion of its own. Two implementations of one conversion is how
 * the one nobody exercises drifts - and only one of the two would be
 * reached by the check, which is the shape this project keeps meeting.
 *
 * `bmType` is zero for a bitmap and there has never been anything else,
 * so a non-zero one is a structure the caller has not filled in rather
 * than a kind we do not support. `bmWidthBytes` is not read: it is a
 * consequence of the width and the depth, and a caller that computed it
 * differently from GDI would have this kernel walk its bits with the
 * wrong stride on its own say-so.
 */
WORD W16CreateBitmapIndirect(DWORD lpbm)
{
    const BITMAP16 *bm = (const BITMAP16 *)w16_ptr(lpbm);

    if (!bm) return 0;

    if (bm->bmType != 0) {
        kprintf("gdi: CreateBitmapIndirect with bmType %d, which is not a "
                "bitmap\n", (int)bm->bmType);
        return 0;
    }

    return W16CreateBitmap(bm->bmWidth, bm->bmHeight,
                           bm->bmPlanes, bm->bmBitsPixel, bm->bmBits);
}


/* ---- fonts a program adds, for Office 4.2's setup -------------------- */

/*
 * **A .FOT HERE IS A FILE OF THIS PROJECT'S OWN**, a signature line and
 * the TrueType file's full path. In 3.1 it was a small NE whose font
 * directory named the .TTF; the only thing that ever reads one is
 * AddFontResource, so the format is ours to choose - the reasoning 16.23
 * used for the registry's file. Office's setup billboards make one with
 * CreateScalableFontResource, add it, draw in the face and remove it.
 */
#define FOT_SIG     "MULLIONFOT\r\n"
#define FOT_OLD_SIG "WIN311FOT\r\n"

static const char *res_path(DWORD name, char *buf, int max)
{
    const char *s = name ? (const char *)w16_ptr(name) : NULL;

    if (!s || !s[0]) return NULL;
    return dos_resolve(s, buf, max);
}

BOOL W16CreateScalableFontResource(WORD hidden, DWORD fot, DWORD ttf,
                                   DWORD curpath)
{
    char fp[VFS_MAX_PATH], tp[VFS_MAX_PATH], line[VFS_MAX_PATH + 16];
    const char *f = res_path(fot, fp, (int)sizeof(fp));
    const char *t = ttf ? (const char *)w16_ptr(ttf) : NULL;
    const char *cur = curpath ? (const char *)w16_ptr(curpath) : NULL;
    struct vfs_file *out;
    int i = 0, j;

    (void)hidden;
    if (!f || !t || !t[0]) return FALSE;

    /* A bare font name is in the directory the caller names, or here. */
    if (cur && cur[0] && !(t[1] == ':' || t[0] == '\\')) {
        for (j = 0; cur[j] && i < (int)sizeof(tp) - 2; j++) tp[i++] = cur[j];
        if (i && tp[i - 1] != '\\') tp[i++] = '\\';
        for (j = 0; t[j] && i < (int)sizeof(tp) - 1; j++) tp[i++] = t[j];
        tp[i] = 0;
        t = tp;
    } else {
        char tmp[VFS_MAX_PATH];
        const char *r = dos_resolve(t, tmp, (int)sizeof(tmp));
        for (j = 0; r[j] && j < (int)sizeof(tp) - 1; j++) tp[j] = r[j];
        tp[j] = 0;
        t = tp;
    }

    for (i = 0; FOT_SIG[i]; i++) line[i] = FOT_SIG[i];
    for (j = 0; t[j] && i < (int)sizeof(line) - 1; j++) line[i++] = t[j];

    if (vfs_create(f, &out) != 0) {
        kprintf("gdi: CreateScalableFontResource could not write \"%s\"\n", f);
        return FALSE;
    }
    j = vfs_write(out, line, (uint32_t)i);
    vfs_close(out);
    kprintf("gdi: CreateScalableFontResource(\"%s\") names %s\n", f, t);
    return j == i ? TRUE : FALSE;
}

/* The TrueType file a name means: itself, or the one a .FOT names. */
static int ttf_of(const char *path, char *out, int max)
{
    uint8_t *b;
    uint32_t n = 0;
    int i, k;

    b = vfs_read_all(path, 4096, &n, 0);
    if (b && n > sizeof(FOT_SIG) - 1) {
        /* And WIN311FOT, which one made before milestone 22 carries. */
        const char *sig = b[0] == 'W' ? FOT_OLD_SIG : FOT_SIG;

        for (i = 0; sig[i] && b[i] == (uint8_t)sig[i]; i++) ;
        if (!sig[i]) {
            for (k = 0; i < (int)n && k < max - 1 && b[i] >= ' '; i++, k++)
                out[k] = (char)b[i];
            out[k] = 0;
            kfree(b);
            return 1;
        }
    }
    if (b) kfree(b);
    for (k = 0; path[k] && k < max - 1; k++) out[k] = path[k];
    out[k] = 0;
    return 1;
}

int W16AddFontResource(DWORD name)
{
    char rp[VFS_MAX_PATH], tp[VFS_MAX_PATH];
    const char *p;
    uint8_t *data;
    uint32_t n = 0;

    /* A module handle - the high word zero - was a font already in
       memory; nothing here is. */
    if (!(name >> 16)) return 0;
    if (!(p = res_path(name, rp, (int)sizeof(rp)))) return 0;
    ttf_of(p, tp, (int)sizeof(tp));

    data = vfs_read_all(tp, 16u * 1024 * 1024, &n, 0);
    if (!data) {
        kprintf("gdi: AddFontResource(\"%s\") - no such file\n", tp);
        return 0;
    }
    if (!tfont_add(tp, data, n)) { kfree(data); return 0; }
    return 1;
}

/*
 * **WIN.INI's [fonts] IS WHAT MAKES AN INSTALLED FONT EVERYBODY'S**, which
 * is how 3.1 did it: a setup program copies its .TTF, makes a .FOT, adds
 * a line under [fonts], and from the next start every program can use
 * the face. Office 4.2 installs twenty-one that way - Book Antiqua,
 * Century Gothic, Impact and the rest - and they are the user's to use
 * because the Office they own shipped them.
 *
 * Read once, on the first question anybody asks about fonts, rather than
 * at boot, so a boot that never draws in one pays nothing. A raster .FON
 * listed there is the system font's business and is passed over; a bare
 * name is in the system directory, which is where setup put it.
 */
void gdi_ini_fonts(void)
{
    static int done, busy;
    static char keys[2048];
    char val[VFS_MAX_PATH], path[VFS_MAX_PATH], tp[VFS_MAX_PATH];
    const char *k;
    int n = 0, added = 0;

    if (done || busy) return;
    busy = 1;

    if (profile_get(w16_win_ini(), "fonts", NULL, "", keys,
                    (int)sizeof keys) > 0) {
        for (k = keys; *k; k += n + 1) {
            const char *sys = w16_system_dir();
            uint8_t *data;
            uint32_t len = 0;
            int i = 0, j, fot, ttf;

            for (n = 0; k[n]; n++) ;
            if (!profile_get(w16_win_ini(), "fonts", k, "", val,
                             (int)sizeof val)) continue;
            for (j = 0; val[j]; j++) ;
            if (j < 4 || val[j - 4] != '.') continue;
            fot = (val[j - 3] | 32) == 'f' && (val[j - 2] | 32) == 'o'
                  && (val[j - 1] | 32) == 't';
            ttf = (val[j - 3] | 32) == 't' && (val[j - 2] | 32) == 't'
                  && (val[j - 1] | 32) == 'f';
            if (!fot && !ttf) continue;

            if (!(val[1] == ':' || val[0] == '\\')) {
                for (j = 0; sys[j] && i < (int)sizeof(path) - 2; j++)
                    path[i++] = sys[j];
                if (i && path[i - 1] != '\\') path[i++] = '\\';
            }
            for (j = 0; val[j] && i < (int)sizeof(path) - 1; j++)
                path[i++] = val[j];
            path[i] = 0;

            ttf_of(path, tp, (int)sizeof(tp));
            data = vfs_read_all(tp, 16u * 1024 * 1024, &len, 0);
            if (!data) {
                kprintf("gdi: [fonts] %s - no such file\n", tp);
                continue;
            }
            if (tfont_add(tp, data, len)) added++;
            else kfree(data);
        }
    }
    if (added) kprintf("gdi: %d TrueType font file(s) from WIN.INI [fonts]\n",
                       added);
    atm_add_fonts();
    done = 1;
    busy = 0;
}

BOOL W16RemoveFontResource(DWORD name)
{
    char rp[VFS_MAX_PATH], tp[VFS_MAX_PATH];
    const char *p;

    if (!(name >> 16)) return FALSE;
    if (!(p = res_path(name, rp, (int)sizeof(rp)))) return FALSE;
    ttf_of(p, tp, (int)sizeof(tp));
    return tfont_remove(tp) ? TRUE : FALSE;
}

/* ---- the Ex forms ------------------------------------------------ */

/*
 * **THE Ex FORMS ARE 3.1's ANSWER TO WIN32, AND EVERY ONE IS A FUNCTION
 * THIS FILE ALREADY HAS.** MoveTo returned the old position packed in a
 * DWORD; Win32 had no room for two 32-bit coordinates in one, so 3.1
 * added MoveToEx and its relatives, which write a POINT or a SIZE
 * through a pointer instead and answer TRUE. Office 4.2's Word and OLE 2
 * import twenty of them between them and nothing else here did, so each
 * is the old call and a store of the DWORD it gave back.
 *
 * The pointer is optional on every one of them, which is the ordinary
 * NULL-means-do-not-tell-me of the API.
 */
static void put_xy(DWORD lp, DWORD packed)
{
    int16_t *p = (int16_t *)w16_ptr(lp);

    if (!p) return;
    p[0] = (int16_t)(packed & 0xFFFF);
    p[1] = (int16_t)(packed >> 16);
}

WORD W16MoveToEx(WORD hdc, int x, int y, DWORD lp)
{
    put_xy(lp, MoveTo(hdc, x, y));
    return TRUE;
}

WORD W16GetCurrentPositionEx(WORD hdc, DWORD lp)
{
    put_xy(lp, GetCurrentPosition(hdc));
    return TRUE;
}

WORD W16GetTextExtentPoint(WORD hdc, DWORD lpsz, int n, DWORD lp)
{
    put_xy(lp, W16GetTextExtent(hdc, lpsz, n));
    return TRUE;
}

WORD W16GetBrushOrgEx(WORD hdc, DWORD lp)
{
    put_xy(lp, W16GetBrushOrg(hdc));
    return TRUE;
}

WORD W16GetBitmapDimensionEx(WORD hbm, DWORD lp)
{
    put_xy(lp, W16GetBitmapDimension(hbm));
    return TRUE;
}

WORD W16SetBitmapDimensionEx(WORD hbm, int x, int y, DWORD lp)
{
    put_xy(lp, W16SetBitmapDimension(hbm, x, y));
    return TRUE;
}

WORD W16GetViewportExtEx(WORD hdc, DWORD lp) { put_xy(lp, GetViewportExt(hdc)); return TRUE; }
WORD W16GetViewportOrgEx(WORD hdc, DWORD lp) { put_xy(lp, GetViewportOrg(hdc)); return TRUE; }
WORD W16GetWindowExtEx(WORD hdc, DWORD lp)   { put_xy(lp, GetWindowExt(hdc));   return TRUE; }
WORD W16GetWindowOrgEx(WORD hdc, DWORD lp)   { put_xy(lp, GetWindowOrg(hdc));   return TRUE; }

WORD W16SetViewportExtEx(WORD hdc, int x, int y, DWORD lp)
{
    put_xy(lp, SetViewportExt(hdc, x, y));
    return TRUE;
}

WORD W16SetViewportOrgEx(WORD hdc, int x, int y, DWORD lp)
{
    put_xy(lp, SetViewportOrg(hdc, x, y));
    return TRUE;
}

WORD W16SetWindowExtEx(WORD hdc, int x, int y, DWORD lp)
{
    put_xy(lp, SetWindowExt(hdc, x, y));
    return TRUE;
}

WORD W16SetWindowOrgEx(WORD hdc, int x, int y, DWORD lp)
{
    put_xy(lp, SetWindowOrg(hdc, x, y));
    return TRUE;
}

/* An offset and a scale are a read and a set, which is all the 3.0
   functions of the same names were. */
WORD W16OffsetViewportOrgEx(WORD hdc, int dx, int dy, DWORD lp)
{
    DWORD o = GetViewportOrg(hdc);

    put_xy(lp, o);
    SetViewportOrg(hdc, (int16_t)(o & 0xFFFF) + dx, (int16_t)(o >> 16) + dy);
    return TRUE;
}

WORD W16OffsetWindowOrgEx(WORD hdc, int dx, int dy, DWORD lp)
{
    DWORD o = GetWindowOrg(hdc);

    put_xy(lp, o);
    SetWindowOrg(hdc, (int16_t)(o & 0xFFFF) + dx, (int16_t)(o >> 16) + dy);
    return TRUE;
}

static int scale(int v, int num, int den)
{
    return den ? (int)(((long)v * num) / den) : v;
}

WORD W16ScaleViewportExtEx(WORD hdc, int xn, int xd, int yn, int yd, DWORD lp)
{
    DWORD e = GetViewportExt(hdc);

    put_xy(lp, e);
    SetViewportExt(hdc, scale((int16_t)(e & 0xFFFF), xn, xd),
                   scale((int16_t)(e >> 16), yn, yd));
    return TRUE;
}

WORD W16ScaleWindowExtEx(WORD hdc, int xn, int xd, int yn, int yd, DWORD lp)
{
    DWORD e = GetWindowExt(hdc);

    put_xy(lp, e);
    SetWindowExt(hdc, scale((int16_t)(e & 0xFFFF), xn, xd),
                 scale((int16_t)(e >> 16), yn, yd));
    return TRUE;
}
