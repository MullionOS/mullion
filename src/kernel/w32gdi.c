/*
 * w32gdi.c - the rest of GDI32 a Win32s program asks for, stage 3: fonts
 * and text metrics, the objects GetObject describes, bitmaps and DIBs,
 * regions out of points and rectangles, the mapping calls' Ex forms, and
 * the printing calls Win32s answered.
 *
 * Win32 widened GDI's structures the way it widened USER's: a LOGFONT's
 * first five fields, a TEXTMETRIC's eleven, a BITMAP's, a LOGPEN's and a
 * LOGBRUSH's are doublewords where Win16's are words. Each is converted
 * here. A DIB is the same in both, so the DIB calls are handed the
 * program's memory directly - which matters, because a picture is larger
 * than any segment a Win16 call could be handed it in.
 */

#include "win32.h"
#include "user.h"
#include "gdi.h"
#include "font.h"
#include "dib.h"
#include "win16seg.h"
#include "win16kernel.h"
#include "serial.h"
#include "gdiobj.h"
#include "prdc.h"

int  W16GetObject(WORD, int, DWORD);
WORD W16CreateBitmap(int, int, WORD, WORD, DWORD);
WORD W16CreateBrushIndirect(DWORD);
WORD W16CreateEllipticRgn(int, int, int, int);
WORD W16CreateDIBPatternBrush(WORD, WORD);
int  W16ExtTextOut(WORD, int, int, WORD, DWORD, DWORD, int, DWORD);

static uint32_t rd32(const uint8_t *b)
{
    return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16
         | (uint32_t)b[3] << 24;
}
static uint32_t rd16(const uint8_t *b) { return (uint32_t)b[0] | (uint32_t)b[1] << 8; }
static void wr32(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8);
    b[2] = (uint8_t)(v >> 16); b[3] = (uint8_t)(v >> 24);
}
static void wr16(uint8_t *b, uint32_t v) { b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8); }
static uint32_t sx16(uint32_t v) { return (uint32_t)(int32_t)(int16_t)(uint16_t)v; }

static DWORD far16(WORD *h, uint32_t n)
{
    *h = W16GlobalAlloc(0x0042, n ? n : 1);
    return *h ? W16GlobalLock(*h) : 0;
}
void w32_free16(WORD h);
static void free16(WORD h) { w32_free16(h); }

/* ---- fonts ------------------------------------------------------------- */

/* LOGFONTA: five LONGs, eight bytes and the face - 60 bytes; Win16's
   is the same with words, 50. */
static void logfont16(const uint8_t *s, LOGFONT16 *lf)
{
    int i;

    lf->lfHeight = (int16_t)rd32(s);
    lf->lfWidth = (int16_t)rd32(s + 4);
    lf->lfEscapement = (int16_t)rd32(s + 8);
    lf->lfOrientation = (int16_t)rd32(s + 12);
    lf->lfWeight = (int16_t)rd32(s + 16);
    lf->lfItalic = s[20]; lf->lfUnderline = s[21]; lf->lfStrikeOut = s[22];
    lf->lfCharSet = s[23]; lf->lfOutPrecision = s[24]; lf->lfClipPrecision = s[25];
    lf->lfQuality = s[26]; lf->lfPitchAndFamily = s[27];
    for (i = 0; i < LF_FACESIZE; i++) lf->lfFaceName[i] = (char)s[28 + i];
    lf->lfFaceName[LF_FACESIZE - 1] = 0;
}

static void logfont32(const LOGFONT16 *lf, uint8_t *d)
{
    int i;

    wr32(d, (uint32_t)(int32_t)lf->lfHeight);
    wr32(d + 4, (uint32_t)(int32_t)lf->lfWidth);
    wr32(d + 8, (uint32_t)(int32_t)lf->lfEscapement);
    wr32(d + 12, (uint32_t)(int32_t)lf->lfOrientation);
    wr32(d + 16, (uint32_t)(int32_t)lf->lfWeight);
    d[20] = lf->lfItalic; d[21] = lf->lfUnderline; d[22] = lf->lfStrikeOut;
    d[23] = lf->lfCharSet; d[24] = lf->lfOutPrecision; d[25] = lf->lfClipPrecision;
    d[26] = lf->lfQuality; d[27] = lf->lfPitchAndFamily;
    for (i = 0; i < LF_FACESIZE; i++) d[28 + i] = (uint8_t)lf->lfFaceName[i];
}

uint32_t W32CreateFontIndirectA(const uint32_t *a)
{
    const uint8_t *s = (const uint8_t *)w32_mem(a[0], 60);
    LOGFONT16 lf;

    if (!s) return 0;
    logfont16(s, &lf);
    return (uint32_t)CreateFontIndirect(&lf);
}

uint32_t W32CreateFontA(const uint32_t *a)
{
    const char *face = a[13] ? w32_str(a[13]) : 0;
    LOGFONT16 lf;
    int i;

    lf.lfHeight = (int16_t)a[0]; lf.lfWidth = (int16_t)a[1];
    lf.lfEscapement = (int16_t)a[2]; lf.lfOrientation = (int16_t)a[3];
    lf.lfWeight = (int16_t)a[4];
    lf.lfItalic = (uint8_t)a[5]; lf.lfUnderline = (uint8_t)a[6];
    lf.lfStrikeOut = (uint8_t)a[7]; lf.lfCharSet = (uint8_t)a[8];
    lf.lfOutPrecision = (uint8_t)a[9]; lf.lfClipPrecision = (uint8_t)a[10];
    lf.lfQuality = (uint8_t)a[11]; lf.lfPitchAndFamily = (uint8_t)a[12];
    for (i = 0; i < LF_FACESIZE - 1 && face && face[i]; i++) lf.lfFaceName[i] = face[i];
    lf.lfFaceName[i] = 0;
    return (uint32_t)CreateFontIndirect(&lf);
}

/* TEXTMETRICA: eleven LONGs, then the four characters, the three flags,
   the pitch and the character set - 53 bytes, 56 with its padding. */
uint32_t W32GetTextMetricsA(const uint32_t *a)
{
    uint8_t *d = (uint8_t *)w32_mem(a[1], 56);
    TEXTMETRIC tm;

    if (!d || !GetTextMetrics((HDC)a[0], &tm)) return 0;
    wr32(d + 0, sx16((uint16_t)tm.tmHeight));
    wr32(d + 4, sx16((uint16_t)tm.tmAscent));
    wr32(d + 8, sx16((uint16_t)tm.tmDescent));
    wr32(d + 12, sx16((uint16_t)tm.tmInternalLeading));
    wr32(d + 16, sx16((uint16_t)tm.tmExternalLeading));
    wr32(d + 20, sx16((uint16_t)tm.tmAveCharWidth));
    wr32(d + 24, sx16((uint16_t)tm.tmMaxCharWidth));
    wr32(d + 28, sx16((uint16_t)tm.tmWeight));
    wr32(d + 32, sx16((uint16_t)tm.tmOverhang));
    wr32(d + 36, sx16((uint16_t)tm.tmDigitizedAspectX));
    wr32(d + 40, sx16((uint16_t)tm.tmDigitizedAspectY));
    d[44] = tm.tmFirstChar; d[45] = tm.tmLastChar;
    d[46] = tm.tmDefaultChar; d[47] = tm.tmBreakChar;
    d[48] = tm.tmItalic; d[49] = tm.tmUnderlined; d[50] = tm.tmStruckOut;
    d[51] = tm.tmPitchAndFamily; d[52] = tm.tmCharSet;
    d[53] = d[54] = d[55] = 0;
    return 1;
}

/* SIZE: two LONGs, where GetTextExtent answers two words in one. */
uint32_t W32GetTextExtentPointA(const uint32_t *a)
{
    const char *s = (const char *)w32_mem(a[1], a[2] ? a[2] : 1);
    uint8_t *d = (uint8_t *)w32_mem(a[3], 8);
    DWORD e;

    if (!s || !d) return 0;
    e = GetTextExtent((HDC)a[0], s, (int)a[2]);
    wr32(d, e & 0xFFFF);
    wr32(d + 4, e >> 16);
    return 1;
}

/* A RECT, a string and an array of INT spacings, each copied into Win16
   memory for the handler that draws them. */
uint32_t W32ExtTextOutA(const uint32_t *a)
{
    uint32_t n = a[6] > 4096 ? 4096 : a[6], i;
    const char *s = n ? (const char *)w32_mem(a[5], n) : "";
    const uint8_t *rc = a[4] ? (const uint8_t *)w32_mem(a[4], 16) : 0;
    const uint8_t *dx = a[7] ? (const uint8_t *)w32_mem(a[7], 4 * (n ? n : 1)) : 0;
    WORD hs = 0, hr = 0, hd = 0;
    DWORD fs = 0, fr = 0, fd = 0;
    int r;

    if (!s) return 0;
    if (n) { fs = far16(&hs, n); if (fs) { char *p = (char *)w16_ptr(fs); for (i = 0; i < n; i++) p[i] = s[i]; } }
    if (rc) {
        fr = far16(&hr, 8);
        if (fr) { uint8_t *p = (uint8_t *)w16_ptr(fr); for (i = 0; i < 4; i++) wr16(p + 2 * i, rd32(rc + 4 * i)); }
    }
    if (dx && n) {
        fd = far16(&hd, 2 * n);
        if (fd) { uint8_t *p = (uint8_t *)w16_ptr(fd); for (i = 0; i < n; i++) wr16(p + 2 * i, rd32(dx + 4 * i)); }
    }
    r = W16ExtTextOut((WORD)a[0], (int)a[1], (int)a[2], (WORD)a[3], fr, fs, (int)n, fd);
    free16(hs); free16(hr); free16(hd);
    return (uint32_t)r;
}

/* Fonts on a disk, and enumerating them, are the font mapper's business
   here: nothing is added and nothing is listed, and a program goes on
   with the faces CreateFont maps to. */
uint32_t W32AddFontResourceA(const uint32_t *a) { (void)a; return 0; }
uint32_t W32RemoveFontResourceA(const uint32_t *a) { (void)a; return 0; }
uint32_t W32EnumFontsA(const uint32_t *a) { (void)a; return 0; }
uint32_t W32GetKerningPairsA(const uint32_t *a) { (void)a; return 0; }
uint32_t W32GetFontData(const uint32_t *a) { (void)a; return 0xFFFFFFFFu; }

/* ---- what GetObject describes ------------------------------------------- */

/*
 * GetObject answers in Win16's shapes, and how many bytes it wrote says
 * which: a BITMAP is 14, a LOGPEN 10, a LOGBRUSH 8, a LOGFONT 50 and a
 * palette's count 2. Each is widened into the program's buffer, and with
 * no buffer the answer is the size the Win32 shape needs.
 */
uint32_t W32GetObjectA(const uint32_t *a)
{
    WORD h;
    DWORD fp = far16(&h, 64);
    const uint8_t *s;
    uint8_t *d;
    int n;
    uint32_t want = 0;

    if (!fp) return 0;
    n = W16GetObject((WORD)a[0], 64, fp);
    s = (const uint8_t *)w16_ptr(fp);
    switch (n) {
    case 14: want = 24; break;
    case 10: want = 16; break;
    case 8:  want = 12; break;
    case 50: want = 60; break;
    case 2:  want = 2;  break;
    default: free16(h); return 0;
    }
    if (!a[2]) { free16(h); return want; }
    if (a[1] < want) want = a[1];
    d = (uint8_t *)w32_mem(a[2], 60);
    if (!d) { free16(h); return 0; }
    {
        uint8_t t[60];
        int i;

        for (i = 0; i < 60; i++) t[i] = 0;
        switch (n) {
        case 14:                                        /* BITMAP */
            wr32(t, sx16(rd16(s))); wr32(t + 4, sx16(rd16(s + 2)));
            wr32(t + 8, sx16(rd16(s + 4))); wr32(t + 12, sx16(rd16(s + 6)));
            wr16(t + 16, s[8]); wr16(t + 18, s[9]);
            wr32(t + 20, 0);
            break;
        case 10:                                        /* LOGPEN */
            wr32(t, rd16(s)); wr32(t + 4, sx16(rd16(s + 2)));
            wr32(t + 8, sx16(rd16(s + 4))); wr32(t + 12, rd32(s + 6));
            break;
        case 8:                                         /* LOGBRUSH */
            wr32(t, rd16(s)); wr32(t + 4, rd32(s + 2)); wr32(t + 8, sx16(rd16(s + 6)));
            break;
        case 50:
            logfont32((const LOGFONT16 *)s, t);
            break;
        case 2:
            wr16(t, rd16(s));
            break;
        }
        for (i = 0; i < (int)want; i++) d[i] = t[i];
    }
    free16(h);
    return want;
}

/* LOGBRUSH: a UINT, a COLORREF and a LONG, 12 bytes against 8. */
uint32_t W32CreateBrushIndirect(const uint32_t *a)
{
    const uint8_t *s = (const uint8_t *)w32_mem(a[0], 12);
    WORD h;
    DWORD fp;
    uint32_t r = 0;

    if (!s || !(fp = far16(&h, 8))) return 0;
    {
        uint8_t *p = (uint8_t *)w16_ptr(fp);
        wr16(p, rd32(s)); wr32(p + 2, rd32(s + 4)); wr16(p + 6, rd32(s + 8));
    }
    r = W16CreateBrushIndirect(fp);
    free16(h);
    return r;
}

/* ---- bitmaps --------------------------------------------------------- */

static uint32_t bitmap_bytes32(uint32_t w, uint32_t h, uint32_t planes, uint32_t bpp)
{
    return ((w * planes * bpp + 15) / 16) * 2 * h;     /* rows to a word */
}

uint32_t W32CreateBitmap(const uint32_t *a)
{
    WORD hbm = W16CreateBitmap((int)a[0], (int)a[1], (WORD)a[2], (WORD)a[3], 0);
    uint32_t n = bitmap_bytes32(a[0], a[1], a[2], a[3]);
    const void *bits = a[4] ? w32_mem(a[4], n) : 0;

    if (hbm && bits) gdi_set_bitmap_bits(hbm, (LONG)n, bits, n);
    return hbm;
}

/* BITMAP: four LONGs, two WORDs and a pointer to the bits. */
uint32_t W32CreateBitmapIndirect(const uint32_t *a)
{
    const uint8_t *s = (const uint8_t *)w32_mem(a[0], 24);
    uint32_t args[5];

    if (!s) return 0;
    args[0] = rd32(s + 4); args[1] = rd32(s + 8);
    args[2] = rd16(s + 16); args[3] = rd16(s + 18); args[4] = rd32(s + 20);
    return W32CreateBitmap(args);
}

uint32_t W32CreateDiscardableBitmap(const uint32_t *a)
{
    return (uint32_t)CreateCompatibleBitmap((HDC)a[0], (int)a[1], (int)a[2]);
}

uint32_t W32GetBitmapBits(const uint32_t *a)
{
    void *p = w32_mem(a[2], a[1] ? a[1] : 1);

    return p ? (uint32_t)gdi_get_bitmap_bits((WORD)a[0], (LONG)a[1], p, a[1]) : 0;
}

uint32_t W32SetBitmapBits(const uint32_t *a)
{
    const void *p = w32_mem(a[2], a[1] ? a[1] : 1);

    return p ? (uint32_t)gdi_set_bitmap_bits((WORD)a[0], (LONG)a[1], p, a[1]) : 0;
}

/* ---- DIBs, in the program's own memory ----------------------------------- */

/*
 * How much a BITMAPINFO and the bits it describes occupy, so that the
 * program's memory can be checked before the native DIB calls read it:
 * the header, the colour table its bit count implies, and the rows.
 */
static uint32_t dib_info_size(const uint8_t *h, uint32_t usage)
{
    uint32_t hs = rd32(h), bpp, used;

    if (hs == 12) {                                     /* BITMAPCOREHEADER */
        bpp = rd16(h + 10);
        return 12 + (bpp <= 8 ? (1u << bpp) * 3 : 0);
    }
    bpp = rd16(h + 14);
    used = rd32(h + 32);
    if (!used && bpp <= 8) used = 1u << bpp;
    if (rd32(h + 16) == 3) used = 3;                    /* BI_BITFIELDS */
    return hs + used * (usage == 1 ? 2u : 4u);
}

static uint32_t dib_bits_size(const uint8_t *h, uint32_t lines)
{
    uint32_t hs = rd32(h), w, bpp, ht;

    if (hs == 12) { w = rd16(h + 4); ht = rd16(h + 6); bpp = rd16(h + 10); }
    else { w = rd32(h + 4); ht = (uint32_t)((int32_t)rd32(h + 8) < 0 ? -(int32_t)rd32(h + 8) : (int32_t)rd32(h + 8)); bpp = rd16(h + 14); }
    if (rd32(h + 16) && hs != 12 && rd32(h + 20)) return rd32(h + 20);   /* compressed */
    if (!lines || lines > ht) lines = ht;
    return ((w * bpp + 31) / 32) * 4 * lines;
}

static const uint8_t *dib_header(uint32_t at)
{
    const uint8_t *h = (const uint8_t *)w32_mem(at, 12);

    if (!h) return 0;
    return (const uint8_t *)w32_mem(at, rd32(h) == 12 ? 12 : 40);
}

uint32_t W32StretchDIBits(const uint32_t *a)
{
    const uint8_t *h = dib_header(a[10]);
    const void *bits, *bmi;

    if (!h) return 0;
    bmi = w32_mem(a[10], dib_info_size(h, a[11]));
    bits = w32_mem(a[9], dib_bits_size(h, 0));
    if (!bmi || !bits) return 0;
    return (uint32_t)StretchDIBits((HDC)a[0], (int)a[1], (int)a[2], (int)a[3], (int)a[4],
                                   (int)a[5], (int)a[6], (int)a[7], (int)a[8],
                                   bits, bmi, (UINT)a[11], a[12]);
}

uint32_t W32SetDIBits(const uint32_t *a)
{
    const uint8_t *h = dib_header(a[5]);
    const void *bits, *bmi;

    if (!h) return 0;
    bmi = w32_mem(a[5], dib_info_size(h, a[6]));
    bits = w32_mem(a[4], dib_bits_size(h, a[3]));
    if (!bmi || !bits) return 0;
    return (uint32_t)SetDIBits((HDC)a[0], (HBITMAP)a[1], (UINT)a[2], (UINT)a[3],
                               bits, bmi, (UINT)a[6]);
}

uint32_t W32GetDIBits(const uint32_t *a)
{
    const uint8_t *h = dib_header(a[5]);
    void *bits = 0, *bmi;

    if (!h) return 0;
    bmi = w32_mem(a[5], dib_info_size(h, a[6]));
    if (a[4]) bits = w32_mem(a[4], dib_bits_size(h, a[3]));
    if (!bmi || (a[4] && !bits)) return 0;
    return (uint32_t)GetDIBits((HDC)a[0], (HBITMAP)a[1], (UINT)a[2], (UINT)a[3],
                               bits, bmi, (UINT)a[6]);
}

uint32_t W32CreateDIBitmap(const uint32_t *a)
{
    const uint8_t *h = dib_header(a[1]);
    const uint8_t *ih = a[4] ? dib_header(a[4]) : 0;
    const void *bits = 0, *bmi = 0;

    if (!h) return 0;
    if (ih) bmi = w32_mem(a[4], dib_info_size(ih, a[5]));
    if (a[3] && ih) bits = w32_mem(a[3], dib_bits_size(ih, 0));
    return (uint32_t)CreateDIBitmap((HDC)a[0], h, a[2], bits, bmi, (UINT)a[5]);
}

/* A packed DIB for a pattern brush: into a Win16 block, which is what the
   Win16 call takes it as. */
static uint32_t dib_pattern(uint32_t at, uint32_t usage)
{
    const uint8_t *h = dib_header(at);
    uint32_t n;
    WORD hm;
    DWORD fp;
    uint32_t r, i;
    const uint8_t *s;

    if (!h) return 0;
    n = dib_info_size(h, usage) + dib_bits_size(h, 0);
    s = (const uint8_t *)w32_mem(at, n);
    if (!s || n > 0xFFF0 || !(fp = far16(&hm, n))) return 0;
    for (i = 0; i < n; i++) ((uint8_t *)w16_ptr(fp))[i] = s[i];
    W16GlobalUnlock(hm);
    r = W16CreateDIBPatternBrush(hm, (WORD)usage);
    free16(hm);
    return r;
}

/* A Win32 HGLOBAL here is its memory's address - see w32kernel2.c. */
uint32_t W32CreateDIBPatternBrush(const uint32_t *a) { return dib_pattern(a[0], a[1]); }
uint32_t W32CreateDIBPatternBrushPt(const uint32_t *a) { return dib_pattern(a[0], a[1]); }

/* ---- palettes: PALETTEENTRY and LOGPALETTE are the same in both ------ */

uint32_t W32CreatePalette(const uint32_t *a)
{
    const uint8_t *p = (const uint8_t *)w32_mem(a[0], 4);

    if (!p || !w32_mem(a[0], 4 + 4 * rd16(p + 2))) return 0;
    return (uint32_t)CreatePalette((const LOGPALETTE16 *)p);
}

uint32_t W32GetPaletteEntries(const uint32_t *a)
{
    PALETTEENTRY *p = a[3] ? (PALETTEENTRY *)w32_mem(a[3], 4 * (a[2] ? a[2] : 1)) : 0;

    return (uint32_t)GetPaletteEntries((HPALETTE)a[0], (UINT)a[1], (UINT)a[2], p);
}

uint32_t W32GetSystemPaletteEntries(const uint32_t *a)
{
    PALETTEENTRY *p = a[3] ? (PALETTEENTRY *)w32_mem(a[3], 4 * (a[2] ? a[2] : 1)) : 0;

    return (uint32_t)GetSystemPaletteEntries((HDC)a[0], (UINT)a[1], (UINT)a[2], p);
}

/* SYSPAL_STATIC: the twenty static colours stay, which is all a screen
   with more than 256 colours ever had. */
uint32_t W32SetSystemPaletteUse(const uint32_t *a) { (void)a; return 1; }

/* ---- regions and points --------------------------------------------- */

uint32_t W32GetRgnBox(const uint32_t *a)
{
    RECT r;
    uint8_t *d = (uint8_t *)w32_mem(a[1], 16);
    int k = GetRgnBox((HRGN)a[0], &r);

    if (d) {
        wr32(d, sx16((uint16_t)r.left)); wr32(d + 4, sx16((uint16_t)r.top));
        wr32(d + 8, sx16((uint16_t)r.right)); wr32(d + 12, sx16((uint16_t)r.bottom));
    }
    return (uint32_t)k;
}

uint32_t W32CreateEllipticRgnIndirect(const uint32_t *a)
{
    const uint8_t *s = (const uint8_t *)w32_mem(a[0], 16);

    return s ? W16CreateEllipticRgn((int)rd32(s), (int)rd32(s + 4),
                                    (int)rd32(s + 8), (int)rd32(s + 12)) : 0;
}

#define MAX_PTS 1024

uint32_t W32CreatePolygonRgn(const uint32_t *a)
{
    static POINT pts[MAX_PTS];
    const uint8_t *s;
    uint32_t n = a[1] > MAX_PTS ? MAX_PTS : a[1], i;

    s = (const uint8_t *)w32_mem(a[0], 8 * (n ? n : 1));
    if (!s) return 0;
    for (i = 0; i < n; i++) { pts[i].x = (int16_t)rd32(s + 8 * i); pts[i].y = (int16_t)rd32(s + 8 * i + 4); }
    return (uint32_t)CreatePolygonRgn(pts, (int)n, (int)a[2]);
}

uint32_t W32LPtoDP(const uint32_t *a)
{
    static POINT pts[MAX_PTS];
    uint8_t *s;
    uint32_t n = a[2] > MAX_PTS ? MAX_PTS : a[2], i;
    BOOL r;

    s = (uint8_t *)w32_mem(a[1], 8 * (n ? n : 1));
    if (!s) return 0;
    for (i = 0; i < n; i++) { pts[i].x = (int16_t)rd32(s + 8 * i); pts[i].y = (int16_t)rd32(s + 8 * i + 4); }
    r = LPtoDP((HDC)a[0], pts, (int)n);
    for (i = 0; i < n; i++) { wr32(s + 8 * i, sx16((uint16_t)pts[i].x)); wr32(s + 8 * i + 4, sx16((uint16_t)pts[i].y)); }
    return (uint32_t)r;
}

/* ---- the Ex forms: the old value into a POINT or a SIZE ---------------- */

static uint32_t old_into(uint32_t at, DWORD old)
{
    uint8_t *d = at ? (uint8_t *)w32_mem(at, 8) : 0;

    if (d) { wr32(d, sx16(old & 0xFFFF)); wr32(d + 4, sx16(old >> 16)); }
    return 1;
}

uint32_t W32MoveToEx(const uint32_t *a) { return old_into(a[3], MoveTo((HDC)a[0], (int)a[1], (int)a[2])); }
uint32_t W32SetWindowOrgEx(const uint32_t *a) { return old_into(a[3], SetWindowOrg((HDC)a[0], (int)a[1], (int)a[2])); }
uint32_t W32SetWindowExtEx(const uint32_t *a) { return old_into(a[3], SetWindowExt((HDC)a[0], (int)a[1], (int)a[2])); }
uint32_t W32SetViewportExtEx(const uint32_t *a) { return old_into(a[3], SetViewportExt((HDC)a[0], (int)a[1], (int)a[2])); }
uint32_t W32SetBrushOrgEx(const uint32_t *a) { return old_into(a[3], SetBrushOrg((HDC)a[0], (int)a[1], (int)a[2])); }
uint32_t W32GetWindowOrgEx(const uint32_t *a) { return old_into(a[1], GetWindowOrg((HDC)a[0])); }

/* ---- device contexts and printing ---------------------------------------- */

/* The display, and nothing else: printing from a Win32s program is stage
   5's, and a printer DC refused is what a machine with none gave. */
/* ---- printing, stage 5 ------------------------------------------------ */
/*
 * Over the printer DC a Win16 program prints through (prdc.c): a DEVMODE
 * is the same bytes in both, a DOCINFOA three doublewords, and an escape's
 * structures are Win16's there - a POINT or a RECT handed back is words,
 * widened here to Win32's longs. The abort procedure is kept and never
 * called, as for Win16: nothing here spools while the program waits.
 */
static int is_display(const char *d)
{
    static const char k[] = "DISPLAY";
    int i;

    for (i = 0; k[i]; i++) if (!d[i] || (d[i] & 0xDF) != k[i]) return 0;
    return !d[i];
}

static uint32_t create_dc(const uint32_t *a, int ic)
{
    const char *drv = a[0] ? w32_str(a[0]) : 0, *dev = a[1] ? w32_str(a[1]) : 0;
    const char *port = a[2] ? w32_str(a[2]) : 0;
    const uint8_t *dm = 0;

    if (drv && is_display(drv)) return (uint32_t)CreateIC();
    if (a[3]) {
        const uint8_t *h = (const uint8_t *)w32_mem(a[3], 40);

        if (h) dm = (const uint8_t *)w32_mem(a[3], (uint32_t)(h[36] | h[37] << 8)
                                                   + (uint32_t)(h[38] | h[39] << 8));
    }
    if (prdc_wants(drv, dev)) return (uint32_t)prdc_create(drv, dev, port, dm, ic);
    kprintf("w32: CreateDC(\"%s\", \"%s\") - no such printer here\n",
            drv ? drv : "", dev ? dev : "");
    return 0;
}

uint32_t W32CreateDCA(const uint32_t *a) { return create_dc(a, 0); }
uint32_t W32CreateICA(const uint32_t *a) { return create_dc(a, 1); }

#define QUERYESCSUPPORT_  8
#define NEXTBAND_         3
#define SETCOPYCOUNT_     17
#define GETPHYSPAGESIZE_  12
#define GETPRINTINGOFFSET_ 13
#define GETSCALINGFACTOR_ 14

uint32_t W32Escape(const uint32_t *a)
{
    struct dc *d = dc_get((HDC)a[0]);
    int esc = (int)a[1], n = 0, i, r;
    int16_t out16[4] = { 0, 0, 0, 0 };
    const void *in = 0;
    uint8_t *out;

    if (!d || !d->pr) return 0;
    switch (esc) {
    case GETPHYSPAGESIZE_: case GETPRINTINGOFFSET_: case GETSCALINGFACTOR_: n = 2; break;
    case NEXTBAND_: n = 4; break;
    case SETCOPYCOUNT_: n = 1; break;
    }
    if (a[3]) in = w32_mem(a[3], a[2] ? a[2] : 4);
    if (!n) return (uint32_t)(int32_t)prdc_escape((HDC)a[0], esc, (int)a[2], in,
                                                  a[4] ? w32_mem(a[4], 4) : 0);
    {
        int16_t in16 = 0;

        /* a count or an escape number arrives as an int: its low word */
        if (in && (esc == SETCOPYCOUNT_ || esc == QUERYESCSUPPORT_))
            in16 = *(const int16_t *)in;
        r = prdc_escape((HDC)a[0], esc, 2, in ? (const void *)&in16 : 0, out16);
    }
    out = a[4] ? (uint8_t *)w32_mem(a[4], 4u * (uint32_t)n) : 0;
    for (i = 0; out && i < n; i++) {
        int32_t v = out16[i];

        out[4 * i] = (uint8_t)v; out[4 * i + 1] = (uint8_t)(v >> 8);
        out[4 * i + 2] = (uint8_t)(v >> 16); out[4 * i + 3] = (uint8_t)(v >> 24);
    }
    return (uint32_t)(int32_t)r;
}

uint32_t W32StartDocA(const uint32_t *a)
{
    const uint8_t *di = a[1] ? (const uint8_t *)w32_mem(a[1], 12) : 0;
    uint32_t name = di ? rd32(di + 4) : 0, outp = di ? rd32(di + 8) : 0;

    return (uint32_t)(int32_t)prdc_start_doc((HDC)a[0], name ? w32_str(name) : 0,
                                             outp ? w32_str(outp) : 0);
}

uint32_t W32StartPage(const uint32_t *a) { return (uint32_t)(int32_t)prdc_start_page((HDC)a[0]); }
uint32_t W32EndPage(const uint32_t *a)   { return (uint32_t)(int32_t)prdc_end_page((HDC)a[0]); }
uint32_t W32EndDoc(const uint32_t *a)    { return (uint32_t)(int32_t)prdc_end_doc((HDC)a[0]); }
uint32_t W32AbortDoc(const uint32_t *a)  { return (uint32_t)(int32_t)prdc_abort_doc((HDC)a[0]); }
uint32_t W32SetAbortProc(const uint32_t *a)
{
    return (uint32_t)(int32_t)prdc_set_abort_proc((HDC)a[0], a[1]);
}

/* ---- what Photoshop's plug-ins ask for, stage 5 ---------------------- */

/* Each width as TextOut would advance - a character the font lacks the
   width of the one drawn in its place - into an int each. */
uint32_t W32GetCharWidthA(const uint32_t *a)
{
    uint32_t c, n;
    uint8_t *out;

    if (a[1] > a[2] || a[2] > 0xFF) return 0;
    n = a[2] - a[1] + 1;
    out = (uint8_t *)w32_mem(a[3], 4 * n);
    if (!out) return 0;
    for (c = a[1]; c <= a[2]; c++) {
        int adv;

        if (!gdi_char_metrics((HDC)a[0], (uint8_t)c, &adv, 0, 0, 0))
            adv = font_char_width((char)c);
        wr32(out + 4 * (c - a[1]), (uint32_t)adv);
    }
    return 1;
}

/* The display's twenty static colours are always there to keep: there is
   no palette to take them over. SYSPAL_STATIC. */
uint32_t W32GetSystemPaletteUse(const uint32_t *a) { (void)a; return 1; }
