#ifndef WIN311_WING_H
#define WIN311_WING_H

#include "types.h"
#include "gdi.h"

/*
 * WING, the 1994 fast graphics library, answered by this kernel rather
 * than by Microsoft's WING.DLL - which reached past GDI into the display
 * driver and is not ours to ship. See wing.c.
 */

/* The ten entry points, through spec/wing.spec. */
WORD  WinGCreateDC(void);
BOOL  W16WinGRecommendDIBFormat(DWORD lpbmi);
WORD  W16WinGCreateBitmap(WORD hdc, DWORD lpbmi, DWORD lplpbits);
DWORD W16WinGGetDIBPointer(WORD hbm, DWORD lpbmi);
WORD  W16WinGGetDIBColorTable(WORD hdc, WORD start, WORD n, DWORD lprgb);
WORD  W16WinGSetDIBColorTable(WORD hdc, WORD start, WORD n, DWORD lprgb);
WORD  W16WinGCreateHalftonePalette(void);
WORD  W16WinGCreateHalftoneBrush(WORD hdc, DWORD color, WORD dither);
BOOL  W16WinGStretchBlt(WORD dst, int x, int y, int w, int h,
                        WORD src, int xs, int ys, int ws, int hs);
BOOL  W16WinGBitBlt(WORD dst, int x, int y, int w, int h,
                    WORD src, int xs, int ys);

/*
 * **THE TWO HALVES KEPT IN STEP.** A WinG bitmap is eight bits a pixel
 * in the program's own memory AND an ordinary 32-bit GDI bitmap, so that
 * every GDI call drawing on it works unchanged. dc_get calls
 * wing_dc_touch for a memory DC, which brings the 32-bit half up to date
 * the first time a call uses it; win16_dispatch calls wing_after_call,
 * which folds back whatever GDI drew. g_wing_count is zero until a
 * program makes one, so every other DC pays one comparison.
 */
extern int g_wing_count;
struct dc;
void wing_dc_touch(struct dc *d);
void wing_after_call(void);
void wing_bitmap_gone(HBITMAP bm);
void wing_task_ended(int task);
void wing_selftest(void);

#endif
