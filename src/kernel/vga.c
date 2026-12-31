/*
 * vga.c - a VGA, as the real-mode games of the era drove it.
 *
 * Milestone 18.4. 18.3 could leave a DOS extender's program writing its
 * own pages and retarget the page tables under it, because DOOM draws in
 * one mode and only ever moves whole planes. An interpreted program goes
 * through here a byte at a time, which is what makes the rest of the card
 * possible - and the games that run in real mode use all of it. Commander
 * Keen draws EGA tiles with WRITE MODE 1, copying four planes at once out
 * of off-screen memory through the latches, and scrolls by moving the
 * CRTC's start address and the attribute controller's pel panning.
 *
 * What is here is the documented register interface and its arithmetic:
 *
 * - four 64K planes, the map mask, the read map, chain 4;
 * - the graphics controller's four write modes, set/reset and its enable,
 *   the rotate count and the logical operation, the bit mask, and both
 *   read modes over the latches;
 * - the CRTC's start address, offset, display end, maximum scan line and
 *   double scanning, which together say what part of the planes is on
 *   the screen and how big it is;
 * - the attribute controller's palette, mode control and pel panning;
 * - the DAC.
 *
 * Text modes are not stored in the planes: B8000 is ordinary memory to
 * the machine and the renderer reads it there, which is what odd/even
 * addressing amounts to for a program that only ever writes characters
 * and attributes. The split screen is not here, nor is anything a program
 * of this set was not seen to use.
 *
 * No kernel in it, so it builds on the host beside x86.c.
 */

#include "vga.h"

/* ------------------------------------------------------------------ */
/* Memory                                                             */
/* ------------------------------------------------------------------ */

static int graphics(const struct vga *v) { return v->gc[6] & 1; }

int vga_text(const struct vga *v) { return !graphics(v); }

int vga_cga(const struct vga *v) { return v->mode >= 4 && v->mode <= 6; }

int vga_window(const struct vga *v)
{
    return graphics(v) && !vga_cga(v);
}

/*
 * The two accesses, over four consecutive 64K planes and registers kept
 * wherever the caller keeps them. The interpreter's VGA is a struct vga;
 * the DOS extender's (18.9) keeps its own planes, because its VESA banks
 * share the buffer - and both have to agree about what a latch copy or a
 * write with three planes in the mask does, so there is one copy of it.
 */
uint8_t vga_read_at(uint8_t *planes, uint8_t *latch, const uint8_t *seq,
                    const uint8_t *gc, uint32_t off)
{
    int p;

    off &= 0xFFFF;
    if (seq[4] & 0x08) return planes[(off & 3) * 0x10000 + (off >> 2)];
    for (p = 0; p < 4; p++) latch[p] = planes[p * 0x10000 + off];
    if (gc[5] & 0x08) {
        /* Read mode 1: a bit for every pixel whose colour, in the planes
           that count, is the colour compare register's. */
        uint8_t r = 0xFF;
        for (p = 0; p < 4; p++) {
            if (!(gc[7] & (1 << p))) continue;
            r &= (uint8_t)((gc[2] & (1 << p)) ? latch[p] : ~latch[p]);
        }
        return r;
    }
    return latch[gc[4] & 3];
}

static uint8_t logic(const uint8_t *gc, uint8_t d, uint8_t latch)
{
    switch ((gc[3] >> 3) & 3) {
    case 1: return d & latch;
    case 2: return d | latch;
    case 3: return d ^ latch;
    }
    return d;
}

void vga_write_at(uint8_t *planes, const uint8_t *latch, const uint8_t *seq,
                  const uint8_t *gc, uint32_t off, uint8_t val)
{
    uint8_t mask = seq[2] & 0x0F, bm = gc[8], rot;
    int mode = gc[5] & 3, p, n;

    off &= 0xFFFF;
    if (seq[4] & 0x08) {
        if (mask & (1 << (off & 3))) planes[(off & 3) * 0x10000 + (off >> 2)] = val;
        return;
    }
    n = gc[3] & 7;
    rot = (uint8_t)((val >> n) | (val << (8 - n)));
    for (p = 0; p < 4; p++) {
        uint8_t d, m = bm;
        if (!(mask & (1 << p))) continue;
        switch (mode) {
        case 1:                                 /* the latches, as they are */
            planes[p * 0x10000 + off] = latch[p];
            continue;
        case 2:
            d = (val & (1 << p)) ? 0xFF : 0x00;
            d = logic(gc, d, latch[p]);
            break;
        case 3:
            m = bm & rot;
            d = (gc[0] & (1 << p)) ? 0xFF : 0x00;
            d = logic(gc, d, latch[p]);
            break;
        default:
            if (gc[1] & (1 << p)) d = (gc[0] & (1 << p)) ? 0xFF : 0x00;
            else d = rot;
            d = logic(gc, d, latch[p]);
            break;
        }
        planes[p * 0x10000 + off] = (uint8_t)((d & m) | (latch[p] & ~m));
    }
}

uint8_t vga_read(struct vga *v, uint32_t off)
{
    return vga_read_at(&v->plane[0][0], v->latch, v->seq, v->gc, off);
}

void vga_write(struct vga *v, uint32_t off, uint8_t val)
{
    vga_write_at(&v->plane[0][0], v->latch, v->seq, v->gc, off, val);
}

/* ------------------------------------------------------------------ */
/* Ports                                                              */
/* ------------------------------------------------------------------ */

uint8_t vga_in(struct vga *v, uint16_t port, int *ok)
{
    uint8_t r;

    *ok = 1;
    switch (port) {
    case 0x3C0: return v->attr_i;
    case 0x3C1: return v->attr[v->attr_i & 0x1F];
    case 0x3C2: return 0x10;                    /* the switch sense line */
    case 0x3C4: return v->seq_i;
    case 0x3C5: return v->seq[v->seq_i & 7];
    case 0x3C6: return v->pel_mask;
    case 0x3C7: return 0x03;                    /* reading */
    case 0x3C8: return v->dac_w;
    case 0x3C9:
        r = v->dac[v->dac_r][v->dac_rc];
        if (++v->dac_rc == 3) { v->dac_rc = 0; v->dac_r++; }
        return r;
    case 0x3CC: return v->misc;
    case 0x3CE: return v->gc_i;
    case 0x3CF: return v->gc[v->gc_i & 15];
    case 0x3D4: case 0x3B4: return v->crtc_i;
    case 0x3D5: case 0x3B5: return v->crtc[v->crtc_i & 31];
    case 0x3DA: case 0x3BA:
        v->attr_ff = 0;
        return (uint8_t)((v->vblank ? 0x08 : 0) | ((v->vblank || v->hblank) ? 0x01 : 0));
    }
    *ok = 0;
    return 0xFF;
}

int vga_out(struct vga *v, uint16_t port, uint8_t val)
{
    switch (port) {
    case 0x3C0:
        if (!v->attr_ff) v->attr_i = val;
        else v->attr[v->attr_i & 0x1F] = val;
        v->attr_ff ^= 1;
        return 1;
    case 0x3C2: v->misc = val; return 1;
    case 0x3C4: v->seq_i = val; return 1;
    case 0x3C5: v->seq[v->seq_i & 7] = val; return 1;
    case 0x3C6: v->pel_mask = val; return 1;
    case 0x3C7: v->dac_r = val; v->dac_rc = 0; return 1;
    case 0x3C8: v->dac_w = val; v->dac_wc = 0; return 1;
    case 0x3C9:
        v->dac[v->dac_w][v->dac_wc] = val & 63;
        if (++v->dac_wc == 3) { v->dac_wc = 0; v->dac_w++; }
        return 1;
    case 0x3CE: v->gc_i = val; return 1;
    case 0x3CF: v->gc[v->gc_i & 15] = val; return 1;
    case 0x3D4: case 0x3B4: v->crtc_i = val; return 1;
    case 0x3D5: case 0x3B5: v->crtc[v->crtc_i & 31] = val; return 1;
    case 0x3D8: case 0x3D9: case 0x3BA: case 0x3DA: case 0x3CA: case 0x3CD:
        if (port == 0x3D9) v->attr[0x1F] = val;     /* CGA colour select, kept here */
        return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Modes                                                              */
/* ------------------------------------------------------------------ */

/* The EGA's sixty-four colours, rgbRGB, which a VGA keeps in DAC 0-63 in
   the sixteen-colour modes: a primary bit is two thirds and a secondary
   one third, in the DAC's six bits. */
static void ega_dac(struct vga *v)
{
    int i;
    for (i = 0; i < 64; i++) {
        v->dac[i][0] = (uint8_t)(((i >> 2) & 1) * 42 + ((i >> 5) & 1) * 21);
        v->dac[i][1] = (uint8_t)(((i >> 1) & 1) * 42 + ((i >> 4) & 1) * 21);
        v->dac[i][2] = (uint8_t)((i & 1) * 42 + ((i >> 3) & 1) * 21);
    }
}

static void ega_attr(struct vga *v)
{
    static const uint8_t def[16] = {
        0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x14, 0x07,
        0x38, 0x39, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F,
    };
    int i;
    for (i = 0; i < 16; i++) v->attr[i] = def[i];
    v->attr[0x11] = 0;
    v->attr[0x12] = 0x0F;
    v->attr[0x13] = 0;
    v->attr[0x14] = 0;
}

int vga_set_mode(struct vga *v, int mode)
{
    int i, p;

    switch (mode) {
    case 0x00: case 0x01: case 0x02: case 0x03: case 0x07:
    case 0x04: case 0x05: case 0x06:
    case 0x0D: case 0x0E: case 0x10: case 0x12: case 0x13:
        break;
    default:
        return 0;
    }
    for (i = 0; i < 32; i++) v->crtc[i] = 0;
    for (i = 0; i < 16; i++) v->gc[i] = 0;
    v->seq[1] = 0x01;
    v->seq[2] = 0x0F;
    v->gc[7] = 0x0F;
    v->gc[8] = 0xFF;
    v->pel_mask = 0xFF;
    v->attr_ff = 0;
    v->mode = mode;
    ega_attr(v);
    ega_dac(v);
    for (i = 64; i < 256; i++) v->dac[i][0] = v->dac[i][1] = v->dac[i][2] = 0;

    v->crtc[0x07] = 0x1F;                       /* display end bit 8 */
    v->crtc[0x12] = 0x8F;                       /* 400 lines */
    switch (mode) {
    case 0x00: case 0x01: case 0x02: case 0x03: case 0x07:
        v->crtc[0x01] = (mode < 2) ? 0x27 : 0x4F;
        v->crtc[0x09] = 0x4F;                   /* 16 lines a row */
        v->crtc[0x0A] = 0x0D;
        v->crtc[0x0B] = 0x0E;
        v->crtc[0x13] = (mode < 2) ? 0x14 : 0x28;
        v->seq[4] = 0x02;
        v->gc[5] = 0x10;
        v->gc[6] = 0x0E;
        v->attr[0x10] = 0x0C;
        break;
    case 0x04: case 0x05: case 0x06:
        v->crtc[0x01] = 0x27;
        v->crtc[0x09] = 0xC1;
        v->crtc[0x13] = 0x14;
        v->seq[4] = 0x02;
        v->gc[5] = 0x30;
        v->gc[6] = 0x0F;
        v->attr[0x10] = 0x01;
        v->attr[0x1F] = 0x30;                   /* palette 1, bright */
        break;
    case 0x0D: case 0x0E:
        v->crtc[0x01] = mode == 0x0D ? 0x27 : 0x4F;
        v->crtc[0x09] = 0xC0;                   /* double scanned */
        v->crtc[0x13] = mode == 0x0D ? 0x14 : 0x28;
        v->seq[4] = 0x06;
        v->gc[6] = 0x05;
        v->attr[0x10] = 0x01;
        break;
    case 0x10:
        v->crtc[0x01] = 0x4F;
        v->crtc[0x09] = 0x40;
        v->crtc[0x12] = 0x5D;                   /* 350 */
        v->crtc[0x13] = 0x28;
        v->seq[4] = 0x06;
        v->gc[6] = 0x05;
        v->attr[0x10] = 0x01;
        break;
    case 0x12:
        v->crtc[0x01] = 0x4F;
        v->crtc[0x07] = 0x3E;
        v->crtc[0x09] = 0x40;
        v->crtc[0x12] = 0xDF;                   /* 480 */
        v->crtc[0x13] = 0x28;
        v->seq[4] = 0x06;
        v->gc[6] = 0x05;
        v->attr[0x10] = 0x01;
        break;
    case 0x13:
        v->crtc[0x01] = 0x4F;
        v->crtc[0x09] = 0x41;
        v->crtc[0x13] = 0x28;
        v->crtc[0x14] = 0x40;
        v->seq[4] = 0x0E;
        v->gc[5] = 0x40;
        v->gc[6] = 0x05;
        v->attr[0x10] = 0x41;
        /*
         * The BIOS's default table: the CGA colours, a grey ramp, then a
         * colour wheel of 24 hues at three intensities and three
         * saturations, and eight blacks. The wheel is formulaic - each
         * hue is a pair of channels at the extremes and one moving
         * between them in four steps - and the five values each band
         * steps through are the documented ones. Wolfenstein 3D draws
         * its sign-on screen in it before it has set a palette of its
         * own, and with the wheel black that screen was black.
         */
        {
            static const uint8_t steps[9][5] = {
                { 0, 16, 31, 47, 63 }, { 31, 39, 47, 55, 63 }, { 45, 49, 54, 58, 63 },
                { 0, 7, 14, 21, 28 },  { 14, 17, 21, 24, 28 }, { 20, 22, 24, 26, 28 },
                { 0, 4, 8, 12, 16 },   { 8, 10, 12, 14, 16 },  { 11, 12, 13, 15, 16 },
            };
            int band, h;
            for (band = 0; band < 9; band++)
                for (h = 0; h < 24; h++) {
                    const uint8_t *s = steps[band];
                    int seg = h / 4, k = h % 4, ch[3];
                    switch (seg) {
                    case 0: ch[0] = s[k];     ch[1] = s[0];     ch[2] = s[4]; break;
                    case 1: ch[0] = s[4];     ch[1] = s[0];     ch[2] = s[4 - k]; break;
                    case 2: ch[0] = s[4];     ch[1] = s[k];     ch[2] = s[0]; break;
                    case 3: ch[0] = s[4 - k]; ch[1] = s[4];     ch[2] = s[0]; break;
                    case 4: ch[0] = s[0];     ch[1] = s[4];     ch[2] = s[k]; break;
                    default: ch[0] = s[0];    ch[1] = s[4 - k]; ch[2] = s[4]; break;
                    }
                    for (p = 0; p < 3; p++) v->dac[32 + band * 24 + h][p] = (uint8_t)ch[p];
                }
        }
        /*
         * The sixteen CGA colours, worked out rather than copied through
         * the attribute palette - which names entries up to 3Fh, the
         * wheel above having just written over them, so yellow, light red
         * and white came out the wheel's pinks until December 2026.
         */
        for (i = 0; i < 16; i++) {
            int hi = (i & 8) ? 21 : 0;
            v->dac[i][0] = (uint8_t)((i & 4 ? 42 : 0) + hi);
            v->dac[i][1] = (uint8_t)(i == 6 ? 21 : (i & 2 ? 42 : 0) + hi);
            v->dac[i][2] = (uint8_t)((i & 1 ? 42 : 0) + hi);
        }
        {
            static const uint8_t grey[16] = {
                0, 5, 8, 11, 14, 17, 20, 24, 28, 32, 36, 40, 45, 50, 56, 63,
            };
            for (i = 0; i < 16; i++)
                v->dac[16 + i][0] = v->dac[16 + i][1] = v->dac[16 + i][2] = grey[i];
        }
        break;
    }
    if (graphics(v) && !vga_cga(v))
        for (p = 0; p < 4; p++)
            for (i = 0; i < 0x10000; i++) v->plane[p][i] = 0;
    return 1;
}

/* ------------------------------------------------------------------ */
/* The picture                                                        */
/* ------------------------------------------------------------------ */

static uint32_t rgb(const struct vga *v, int i)
{
    uint32_t r = v->dac[i][0] & 63, g = v->dac[i][1] & 63, b = v->dac[i][2] & 63;
    return (r << 2 | r >> 4) << 16 | (g << 2 | g >> 4) << 8 | (b << 2 | b >> 4);
}

/* A sixteen-colour index, through the attribute palette, to the DAC. */
static int attr_dac(const struct vga *v, int i)
{
    int a = v->attr[i & 15] & 0x3F;
    if (v->attr[0x10] & 0x80)
        return (a & 0x0F) | (v->attr[0x14] & 0x0F) << 4;
    return a | (v->attr[0x14] & 0x0C) << 4;
}

uint32_t vga_text_colour(const struct vga *v, int index)
{
    return rgb(v, attr_dac(v, index));
}

uint32_t vga_dac_colour(const struct vga *v, int index)
{
    return rgb(v, index & 0xFF);
}

static int lines(const struct vga *v)
{
    int vde = v->crtc[0x12] | (v->crtc[7] & 0x02) << 7 | (v->crtc[7] & 0x40) << 3;
    return vde + 1;
}

void vga_text_geometry(const struct vga *v, int *cols, int *rows,
                       int *cursor, int *cstart, int *cend, int *cheight)
{
    int ch = (v->crtc[9] & 0x1F) + 1;

    *cols = v->crtc[1] + 1;
    if (*cols < 40) *cols = 40;
    if (*cols > 132) *cols = 80;
    *rows = lines(v) / ch;
    if (*rows < 1 || *rows > 60) *rows = 25;
    *cursor = (v->crtc[0x0E] << 8 | v->crtc[0x0F]) - (v->crtc[0x0C] << 8 | v->crtc[0x0D]);
    *cstart = v->crtc[0x0A] & 0x1F;
    *cend = v->crtc[0x0B] & 0x1F;
    /* Off: the disable bit, or a start below the end, which a VGA shows as
       no cursor at all (an EGA wrapped it round the cell). */
    if ((v->crtc[0x0A] & 0x20) || *cstart > *cend || *cstart >= ch) *cstart = -1;
    *cheight = ch;
}

void vga_render(struct vga *v, const uint8_t *mem, uint8_t *frame,
                int *w, int *h, uint32_t *pal)
{
    int x, y, i, width, height, scan, pitch;
    uint32_t start = (uint32_t)v->crtc[0x0C] << 8 | v->crtc[0x0D];

    scan = ((v->crtc[9] & 0x1F) + 1) * ((v->crtc[9] & 0x80) ? 2 : 1);
    height = lines(v) / scan;
    if (height < 1) height = 200;
    if (height > 480) height = 480;
    pitch = v->crtc[0x13] * 2;

    if (vga_cga(v)) {
        uint8_t cs = v->attr[0x1F];
        static const int cga[2][4] = { { 0, 2, 4, 6 }, { 0, 3, 5, 7 } };
        width = v->mode == 6 ? 640 : 320;
        height = 200;
        for (y = 0; y < 200; y++) {
            const uint8_t *row = mem + 0xB8000 + (y & 1) * 0x2000 + (y >> 1) * 80;
            for (x = 0; x < width; x++) {
                int px;
                if (v->mode == 6) px = (row[x >> 3] >> (7 - (x & 7))) & 1 ? 15 : 0;
                else {
                    int c = (row[x >> 2] >> (6 - 2 * (x & 3))) & 3;
                    if (!c) px = cs & 15;
                    else px = cga[(cs >> 5) & 1][c] + ((cs & 0x10) ? 8 : 0);
                }
                frame[y * width + x] = (uint8_t)px;
            }
        }
        for (i = 0; i < 16; i++) pal[i] = rgb(v, v->attr[i] & 0x3F);
        *w = width;
        *h = height;
        return;
    }

    if (v->attr[0x10] & 0x40) {                 /* 256 colours */
        int pan = (v->attr[0x13] & 7) >> 1;
        width = (v->crtc[1] + 1) * 4;
        if (width > 400) width = 320;
        for (y = 0; y < height; y++) {
            uint32_t row = start + (uint32_t)(y * pitch);
            uint8_t *d = frame + y * width;
            for (x = 0; x < width; x++) {
                uint32_t px = (uint32_t)(x + pan);
                d[x] = v->plane[px & 3][(row + (px >> 2)) & 0xFFFF];
            }
        }
        for (i = 0; i < 256; i++) pal[i] = rgb(v, i);
    } else {                                    /* sixteen, planar */
        int pan = v->attr[0x13] & 7;
        uint8_t en = v->attr[0x12] & 0x0F;
        width = (v->crtc[1] + 1) * 8;
        if (width > 800) width = 640;
        for (y = 0; y < height; y++) {
            uint32_t row = start + (uint32_t)(y * pitch);
            uint8_t *d = frame + y * width;
            for (x = 0; x < width; x++) {
                uint32_t px = (uint32_t)(x + pan);
                uint32_t o = (row + (px >> 3)) & 0xFFFF;
                int bit = 7 - (int)(px & 7), c;
                c = ((v->plane[0][o] >> bit) & 1)
                  | ((v->plane[1][o] >> bit) & 1) << 1
                  | ((v->plane[2][o] >> bit) & 1) << 2
                  | ((v->plane[3][o] >> bit) & 1) << 3;
                d[x] = (uint8_t)(c & en);
            }
        }
        for (i = 0; i < 16; i++) pal[i] = rgb(v, attr_dac(v, i));
    }
    *w = width;
    *h = height;
}
