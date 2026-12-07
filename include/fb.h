#ifndef FB_H
#define FB_H

#include "types.h"

/* Windows 3.1 default palette entries we actually use. */
#define C_DESKTOP   0x008080u   /* teal                      */
#define C_FACE      0xC0C0C0u   /* button face / window gray */
#define C_SHADOW    0x808080u
#define C_HILIGHT   0xFFFFFFu
#define C_FRAME     0x000000u
#define C_CAPTION   0x000080u   /* active caption navy       */
#define C_CAPTXT    0xFFFFFFu
#define C_WINDOW    0xFFFFFFu

/*
 * Integer scaling.
 *
 * Everything above this line draws at a LOGICAL resolution and knows
 * nothing about the panel. On a high-resolution display the logical
 * surface is a backbuffer, and fb_present replicates each logical pixel
 * into a square block on the real framebuffer.
 *
 * This is the only honest way to be a carbon copy on modern hardware.
 * The chrome was measured at 640x480 and every metric follows from it;
 * drawing those same pixels 1:1 on a 1080p panel is not more faithful,
 * it is differently unfaithful, because the result is a third the
 * relative size a 1993 user saw. Scaling by a whole number keeps every
 * pixel exactly as 3.x drew it - there are simply more of them each.
 *
 * Non-integer scaling would blur, which would be worse than either.
 */
int  fb_init(uint32_t addr, uint32_t pitch, uint32_t w, uint32_t h, uint8_t bpp);

/* main.c's early ladder: the next small square in the second row, straight
   into GRUB's framebuffer, for a hang before there is a log to read. */
void boot_tag(uint32_t colour);
int  fb_ready(void);

/* The LOGICAL size, which is what everything above draws in. */
uint32_t fb_width(void);
uint32_t fb_height(void);

/* The panel's own size, and the whole-number factor between them. */
uint32_t fb_phys_width(void);
uint32_t fb_phys_height(void);
uint32_t fb_scale(void);

/*
 * Push whatever has changed to the panel. There is a backbuffer at every
 * scale - at 1x since the first real machine, whose framebuffer is
 * uncached and shows every paint as it happens - and the logical surface
 * IS the panel only when there was no memory for one. Cheap when little
 * changed, because the dirty rectangle below bounds it. WHEN to call it
 * is msg_present's business.
 */
void fb_present(void);

/*
 * THE BUILD STAMP: one line of text in the screen's lower right corner,
 * drawn onto the PANEL as each present reaches that corner, and never
 * into the backbuffer - so no program reading the screen back, and no
 * window painting there, ever sees it or covers it. It is what makes a
 * photograph of the screen say which build it is. NULL takes it away;
 * `nowatermark` on the boot line never sets it. Not 1993, deliberately:
 * the person whose project this is asked for it, November 2026.
 */
void fb_set_stamp(const char *text);

/*
 * The panel itself, bypassing the backbuffer: drawn on in logical
 * coordinates, held so that nothing is presented over it, and released
 * by putting the whole backbuffer back. For the Ctrl+Alt+Del screen,
 * which is drawn from an interrupt over a program that may never paint
 * again. See fb.c.
 */
int  fb_has_backbuffer(void);
void fb_hold(int on);
void fb_panel_pixel(int x, int y, uint32_t rgb);
void fb_panel_fill(uint32_t rgb);
void fb_panel_blit8(const uint8_t *pix, int w, int h, const uint32_t *pal);

/*
 * The size the boot menu asked for, from `mode=WxH` on the command line.
 * Under VBE or GOP the firmware has already set it; a display driver
 * that sets its own mode - virtio-gpu - reads it here. 0 if none.
 */
void fb_request_mode(uint32_t w, uint32_t h);
int  fb_requested_mode(uint32_t *w, uint32_t *h);

/*
 * A display whose scanout is not the memory being drawn in - virtio-gpu,
 * whose host copy is updated only when told - is told here, with the
 * PANEL rectangle that changed, after every present that changed one.
 */
void fb_set_flush(void (*flush)(uint32_t x, uint32_t y, uint32_t w,
                                uint32_t h));

/*
 * The dirty rectangle, exposed rather than wrapped because dc_plot marks
 * it once per pixel and a function call there would be felt. Nothing
 * outside fb.c and dc_plot should touch these.
 */
extern int g_fb_dx0, g_fb_dy0, g_fb_dx1, g_fb_dy1;

static inline void fb_mark(int x, int y)
{
    if (x < g_fb_dx0) g_fb_dx0 = x;
    if (y < g_fb_dy0) g_fb_dy0 = y;
    if (x >= g_fb_dx1) g_fb_dx1 = x + 1;
    if (y >= g_fb_dy1) g_fb_dy1 = y + 1;
}

/* Whether anything has been drawn that has not been presented. */
static inline int fb_dirty(void)
{
    return g_fb_dx1 > g_fb_dx0 && g_fb_dy1 > g_fb_dy0;
}

/* For GDI to wrap the display in a surface. Pitch is in bytes. */
uint8_t *fb_bits(void);
uint32_t fb_pitch(void);

void fb_pixel(int x, int y, uint32_t rgb);
void fb_fill(int x, int y, int w, int h, uint32_t rgb);
void fb_hline(int x, int y, int w, uint32_t rgb);
void fb_vline(int x, int y, int h, uint32_t rgb);
void fb_frame(int x, int y, int w, int h, uint32_t rgb);

/* Inverts a pixel in place. DSTINVERT will want a rectangle form of it. */
void fb_invert_pixel(int x, int y);

/* Reads a pixel back. Off-screen reads give 0, which is what makes the
   cursor's save-under safe at the edges of the display. */
uint32_t fb_peek(int x, int y);

/* Raised (depth > 0) or sunken (depth < 0) bevel, drawn as explicit
   light/dark line pairs the way the real non-client area was. */
void fb_bevel(int x, int y, int w, int h, int depth);

#endif
