#ifndef WIN311_VGA_H
#define WIN311_VGA_H

#include "types.h"

/*
 * A VGA, as a real-mode program drives it - milestone 18.4. See vga.c.
 *
 * Four 64K planes behind the 64K window at A0000, the sequencer, the
 * graphics controller with its latches and write modes, the CRTC, the
 * attribute controller and the DAC. Like x86.c it has no screen and no
 * kernel in it: a frame is rendered into a buffer of palette indices and
 * the machine around it decides where that goes.
 */

struct vga {
    uint8_t  plane[4][0x10000];
    uint8_t  latch[4];
    uint8_t  seq[8], seq_i;
    uint8_t  gc[16], gc_i;
    uint8_t  crtc[32], crtc_i;
    uint8_t  attr[32], attr_i, attr_ff;
    uint8_t  misc;
    uint8_t  dac[256][3];
    uint8_t  dac_w, dac_wc, dac_r, dac_rc, pel_mask;
    int      mode;                  /* the BIOS mode last set           */
    int      vblank, hblank;        /* the machine's clock says         */
};

/* Whether the A0000 window is planar video memory now, rather than RAM. */
int  vga_window(const struct vga *v);
int  vga_text(const struct vga *v);
int  vga_cga(const struct vga *v);

uint8_t vga_read(struct vga *v, uint32_t off);
void    vga_write(struct vga *v, uint32_t off, uint8_t val);
uint8_t vga_read_at(uint8_t *planes, uint8_t *latch, const uint8_t *seq,
                    const uint8_t *gc, uint32_t off);
void    vga_write_at(uint8_t *planes, const uint8_t *latch, const uint8_t *seq,
                     const uint8_t *gc, uint32_t off, uint8_t val);
uint8_t vga_in(struct vga *v, uint16_t port, int *ok);
int     vga_out(struct vga *v, uint16_t port, uint8_t val);

/* INT 10h AH=00h: the registers a mode starts with. 0 if not known. */
int  vga_set_mode(struct vga *v, int mode);

/* The picture: palette indices into `frame`, its size, and the palette as
   0x00RRGGBB. `mem` is the machine's memory, for a CGA mode's B8000. A
   text mode is not rendered here, having no font. */
void vga_render(struct vga *v, const uint8_t *mem, uint8_t *frame,
                int *w, int *h, uint32_t *pal);

/* Text: columns, rows, the cursor's cell and its start and end lines. */
void vga_text_geometry(const struct vga *v, int *cols, int *rows,
                       int *cursor, int *cstart, int *cend, int *cheight);
uint32_t vga_text_colour(const struct vga *v, int index);
/* DAC entry `index` as 0x00RRGGBB, for a picture drawn outside the planes. */
uint32_t vga_dac_colour(const struct vga *v, int index);

#endif
