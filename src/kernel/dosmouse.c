/*
 * INT 33h: a mouse driver for a DOS program, shared by the interpreter
 * and the extender. See dosmouse.h for what was measured before it was
 * written and what is refused.
 *
 * **THE POSITION IS IN VIRTUAL COORDINATES, AND THE MOTION IS IN
 * MICKEYS.** A program reads where the pointer is in the driver's own
 * grid - 640 across in every standard mode, and 200, 350 or 480 down by
 * the mode - and how far the mouse moved, in the device's own counts,
 * separately. The two are tied by the mickey-to-pixel ratio, which by
 * default is 8 mickeys for 8 pixels across and 16 for 8 down: a mouse
 * moved the same distance travels half as far vertically, which is what
 * the documented defaults say and what makes a 640 by 200 screen feel
 * square. A count of the device is a mickey here; the ratio is what a
 * program that wants it faster changes.
 *
 * **A TEXT MODE REPORTS THE CELL, NOT THE POSITION**: the grid is still
 * 640 by 200 and each character is eight units of it each way, and what
 * 03h answers is rounded down to the cell's corner. A program dividing by
 * eight gets the column whichever it assumed.
 *
 * Both halves touch the same state from different contexts - the motion
 * from the mouse's interrupt, a call from a trap or the interpreter's
 * thread - so each takes the interrupt flag for the few lines it needs.
 */
#include "dosmouse.h"
#include "io.h"
#include "serial.h"

static int      g_mode = 3;
static int      g_reset;                /* a program has called 00h      */
static int32_t  g_x, g_y;               /* virtual coordinates           */
static int32_t  g_fx, g_fy;             /* the eighths not yet moved     */
static int32_t  g_minx, g_maxx, g_miny, g_maxy;
static int32_t  g_rx = 8, g_ry = 16;    /* mickeys per 8 pixels          */
static int32_t  g_mick_x, g_mick_y;     /* since 0Bh last asked          */
static int      g_buttons;
static int      g_cursor = -1;          /* shown at 0, hidden below      */
static uint16_t g_press_n[3], g_rel_n[3];
static int32_t  g_press_x[3], g_press_y[3], g_rel_x[3], g_rel_y[3];
static uint16_t g_sens[3] = { 50, 50, 50 };
static uint16_t g_page;
static uint8_t  g_asked[32];            /* a bit per function, logged once */
static uint32_t g_calls, g_moves, g_handed;  /* for the line at the end   */
static uint32_t g_seen;                 /* 03h answers that had moved    */
static int32_t  g_last_x = -1, g_last_y = -1;
static uint16_t g_hmask, g_hpend, g_hsel;   /* the event handler: 0Ch    */
static uint32_t g_hoff;
static int      g_hpm;
static uint32_t g_gen;                  /* moves and shows, for a redraw */
static int      g_nsaved;               /* 16h's saved states          */

/*
 * **THE POINTER, DRAWN OVER THE PICTURE AND NEVER INTO IT.** A 1993 driver
 * wrote its pointer into video memory with a save-under, which is why a
 * program hid it with 02h before drawing and showed it with 01h after.
 * Here it is put on the frame as it goes to the panel and taken off
 * again, so a program that forgets to hide it cannot leave a trail and
 * one that reads the screen back reads its own pixels. The rule a pixel
 * follows is the driver's: AND with the screen mask, XOR with the cursor
 * mask, a bit at a time - 09h's two sixteen-word masks in a graphics mode
 * and 0Ah's two words over a character and its attribute in text.
 *
 * The default shape is an arrow drawn here: '#' is black, '.' white and
 * a space leaves the screen alone. Its hotspot is the tip.
 */
static const char *const g_arrow[16] = {
    "#               ",
    "##              ",
    "#.#             ",
    "#..#            ",
    "#...#           ",
    "#....#          ",
    "#.....#         ",
    "#......#        ",
    "#.......#       ",
    "#........#      ",
    "#.....#####     ",
    "#..#..#         ",
    "#.# #..#        ",
    "##  #..#        ",
    "#    #..#       ",
    "      ##        ",
};
static uint16_t g_and[16], g_xor[16];   /* 09h's masks, bit 15 the left  */
static int      g_hotx, g_hoty;
static uint16_t g_tscreen = 0x77FF, g_tcursor = 0x7700;   /* 0Ah's     */
static int      g_ex_on;                /* 10h's area, until 01h         */
static int32_t  g_ex_l, g_ex_t, g_ex_r, g_ex_b;

static void default_shape(void)
{
    int r, c;

    for (r = 0; r < 16; r++) {
        uint16_t a = 0, x = 0;
        for (c = 0; c < 16; c++) {
            char p = g_arrow[r][c];
            a = (uint16_t)(a << 1 | (p == ' '));
            x = (uint16_t)(x << 1 | (p == '.'));
        }
        g_and[r] = a;
        g_xor[r] = x;
    }
    g_hotx = g_hoty = 0;
    g_tscreen = 0x77FF;
    g_tcursor = 0x7700;
}

static int text_mode(int m) { return m <= 3 || m == 7; }

static int32_t max_y_for(int m)
{
    if (m == 0x0F || m == 0x10) return 349;
    if (m == 0x11 || m == 0x12) return 479;
    return 199;
}

static void clamp(void)
{
    if (g_x < g_minx) g_x = g_minx;
    if (g_x > g_maxx) g_x = g_maxx;
    if (g_y < g_miny) g_y = g_miny;
    if (g_y > g_maxy) g_y = g_maxy;
}

/* What 00h and 21h set: the ranges for the mode, the pointer in the
   middle and hidden, the ratio and the counters back to their start. */
static void reset_state(void)
{
    int i;

    g_minx = 0; g_maxx = 639;
    g_miny = 0; g_maxy = max_y_for(g_mode);
    g_x = (g_maxx + 1) / 2;
    g_y = (g_maxy + 1) / 2;
    g_fx = g_fy = 0;
    g_rx = 8; g_ry = 16;
    g_mick_x = g_mick_y = 0;
    g_cursor = -1;
    g_page = 0;
    g_ex_on = 0;
    default_shape();
    g_gen++;
    g_hmask = g_hpend = 0;                      /* a reset removes it */
    for (i = 0; i < 3; i++) {
        g_press_n[i] = g_rel_n[i] = 0;
        g_press_x[i] = g_press_y[i] = g_rel_x[i] = g_rel_y[i] = 0;
    }
}

void dosmouse_start(void)
{
    uint64_t f = irq_save();
    int i;

    g_reset = 0;
    g_buttons = 0;
    g_nsaved = 0;
    g_calls = g_moves = g_handed = g_seen = 0;
    g_last_x = g_last_y = -1;
    for (i = 0; i < 32; i++) g_asked[i] = 0;
    reset_state();
    irq_restore(f);
}

void dosmouse_stop(void)
{
    if (g_calls)
        kprintf("dosmouse: %u calls, %u movements; %u mickeys handed over "
                "and %u positions read that had moved%s\n", g_calls, g_moves,
                g_handed, g_seen,
                g_reset ? "" : " - and never reset, so the program did not"
                              " look for a mouse");
}

void dosmouse_mode(int mode)
{
    uint64_t f = irq_save();

    /* A mode set hides the pointer and resets the vertical range, which
       is what a 1993 driver did on INT 10h AH=00h - a program that set
       its ranges after the mode keeps them, one that set them before
       does not, and both of those are what such a program saw. */
    g_mode = mode & 0x7F;
    g_miny = 0;
    g_maxy = max_y_for(g_mode);
    g_cursor = -1;
    clamp();
    irq_restore(f);
}

static void report_x(int32_t *x, int32_t *y)
{
    *x = g_x;
    *y = g_y;
    if (text_mode(g_mode)) { *x &= ~7; *y &= ~7; }
}

void dosmouse_motion(int dx, int dy, int buttons)
{
    uint64_t f = irq_save();
    int changed, b, x, y;

    if (dx || dy) g_moves++;
    g_mick_x += dx;
    g_mick_y += dy;

    /* Mickeys to virtual pixels through the ratio, keeping the remainder
       so a slow mouse still moves. */
    g_fx += dx * 8;
    g_fy += dy * 8;
    g_x += g_fx / g_rx; g_fx %= g_rx;
    g_y += g_fy / g_ry; g_fy %= g_ry;
    clamp();
    if (dx || dy) g_gen++;

    changed = (g_buttons ^ buttons) & 7;
    report_x(&x, &y);
    if (dx || dy) g_hpend |= (uint16_t)(g_hmask & 0x01);
    for (b = 0; b < 3; b++) {
        /* The call mask's bits: moved, then left, right and middle,
           pressed and released, in that order. */
        uint16_t bit;
        if (!(changed & (1 << b))) continue;
        bit = (uint16_t)(1 << (1 + 2 * (b == 0 ? 0 : b == 1 ? 1 : 2)
                                 + !(buttons & (1 << b))));
        g_hpend |= (uint16_t)(g_hmask & bit);
        if (buttons & (1 << b)) {
            g_press_n[b]++; g_press_x[b] = x; g_press_y[b] = y;
        } else {
            g_rel_n[b]++; g_rel_x[b] = x; g_rel_y[b] = y;
        }
    }
    g_buttons = buttons & 7;
    irq_restore(f);
}

static void asked(int fn, const char *what)
{
    if (fn < 0 || fn > 255 || (g_asked[fn >> 3] & (1 << (fn & 7)))) return;
    g_asked[fn >> 3] |= (uint8_t)(1 << (fn & 7));
    kprintf("dosmouse: function %02xh asked for%s%s\n", (uint32_t)fn,
            what ? " - " : "", what ? what : "");
}

static int32_t sorted_min(int32_t a, int32_t b) { return a < b ? a : b; }
static int32_t sorted_max(int32_t a, int32_t b) { return a < b ? b : a; }

/*
 * **15h, 16h AND 17h: THE DRIVER'S STATE, SAVED AND PUT BACK** - which a
 * program does around a child that will reset the mouse; One Must Fall
 * 2097 asks the size first. The buffer is the caller's and what is in it
 * was the driver's business, so the state is kept here instead, two deep,
 * and the buffer is only a size to allocate.
 */
struct mstate {
    int32_t minx, maxx, miny, maxy, x, y, rx, ry, ex_l, ex_t, ex_r, ex_b;
    int cursor, ex_on, hotx, hoty, hpm;
    uint16_t hmask, hsel, page, tscreen, tcursor, sens[3], and_[16], xor_[16];
    uint32_t hoff;
};
static struct mstate g_saved[2];

static void state_save(struct mstate *m)
{
    int i;
    m->minx = g_minx; m->maxx = g_maxx; m->miny = g_miny; m->maxy = g_maxy;
    m->x = g_x; m->y = g_y; m->rx = g_rx; m->ry = g_ry;
    m->ex_l = g_ex_l; m->ex_t = g_ex_t; m->ex_r = g_ex_r; m->ex_b = g_ex_b;
    m->cursor = g_cursor; m->ex_on = g_ex_on; m->hotx = g_hotx; m->hoty = g_hoty;
    m->hpm = g_hpm; m->hmask = g_hmask; m->hsel = g_hsel; m->hoff = g_hoff;
    m->page = g_page; m->tscreen = g_tscreen; m->tcursor = g_tcursor;
    for (i = 0; i < 3; i++) m->sens[i] = g_sens[i];
    for (i = 0; i < 16; i++) { m->and_[i] = g_and[i]; m->xor_[i] = g_xor[i]; }
}

static void state_load(const struct mstate *m)
{
    int i;
    g_minx = m->minx; g_maxx = m->maxx; g_miny = m->miny; g_maxy = m->maxy;
    g_x = m->x; g_y = m->y; g_rx = m->rx; g_ry = m->ry;
    g_ex_l = m->ex_l; g_ex_t = m->ex_t; g_ex_r = m->ex_r; g_ex_b = m->ex_b;
    g_cursor = m->cursor; g_ex_on = m->ex_on; g_hotx = m->hotx; g_hoty = m->hoty;
    g_hpm = m->hpm; g_hmask = m->hmask; g_hsel = m->hsel; g_hoff = m->hoff;
    g_hpend = 0;
    g_page = m->page; g_tscreen = m->tscreen; g_tcursor = m->tcursor;
    for (i = 0; i < 3; i++) g_sens[i] = m->sens[i];
    for (i = 0; i < 16; i++) { g_and[i] = m->and_[i]; g_xor[i] = m->xor_[i]; }
    g_gen++;
}

void dosmouse_int33(struct dosmouse_regs *r)
{
    uint64_t f = irq_save();
    int fn = r->ax, b;
    int32_t x, y;

    g_calls++;
    switch (fn) {
    case 0x00:                                  /* reset and status */
    case 0x21:                                  /* software reset   */
        asked(fn, 0);
        reset_state();
        g_reset = 1;
        r->ax = 0xFFFF;
        r->bx = 2;
        break;
    case 0x01: asked(fn, 0);
        if (g_cursor < 0) g_cursor++;
        g_ex_on = 0;
        g_gen++;
        break;
    case 0x02: asked(fn, 0); g_cursor--; g_gen++; break;
    case 0x03:
        asked(fn, 0);
        report_x(&x, &y);
        if (g_last_x >= 0 && (x != g_last_x || y != g_last_y)) g_seen++;
        g_last_x = x; g_last_y = y;
        r->bx = (uint16_t)g_buttons;
        r->cx = (uint16_t)x;
        r->dx = (uint16_t)y;
        break;
    case 0x04:
        asked(fn, 0);
        g_x = (int16_t)r->cx; g_y = (int16_t)r->dx;
        g_fx = g_fy = 0;
        clamp();
        g_gen++;
        break;
    case 0x05: case 0x06:
        asked(fn, 0);
        b = r->bx < 3 ? r->bx : 0;
        r->ax = (uint16_t)g_buttons;
        if (fn == 0x05) {
            r->bx = g_press_n[b]; r->cx = (uint16_t)g_press_x[b];
            r->dx = (uint16_t)g_press_y[b]; g_press_n[b] = 0;
        } else {
            r->bx = g_rel_n[b]; r->cx = (uint16_t)g_rel_x[b];
            r->dx = (uint16_t)g_rel_y[b]; g_rel_n[b] = 0;
        }
        break;
    case 0x07: case 0x08: {
        int32_t a = (int16_t)r->cx, c = (int16_t)r->dx;
        asked(fn, 0);
        if (fn == 0x07) { g_minx = sorted_min(a, c); g_maxx = sorted_max(a, c); }
        else            { g_miny = sorted_min(a, c); g_maxy = sorted_max(a, c); }
        clamp();
        break;
    }
    case 0x09:                                  /* graphics shape */
        asked(fn, r->shape ? 0 : "a shape its caller could not read");
        if (r->shape) {
            int i;
            for (i = 0; i < 16; i++) {
                g_and[i] = (uint16_t)(r->shape[i * 2] | r->shape[i * 2 + 1] << 8);
                g_xor[i] = (uint16_t)(r->shape[32 + i * 2] | r->shape[33 + i * 2] << 8);
            }
            g_hotx = (int16_t)r->bx;
            g_hoty = (int16_t)r->cx;
            g_gen++;
        }
        break;
    case 0x0A:                                  /* text cursor */
        /* BX 0 is the software cursor, its two masks; BX 1 asks for the
           hardware one, which here is the attribute inverted as well. */
        asked(fn, r->bx ? "the hardware text cursor, drawn as the software one" : 0);
        if (r->bx == 0) { g_tscreen = r->cx; g_tcursor = r->dx; }
        else { g_tscreen = 0x77FF; g_tcursor = 0x7700; }
        g_gen++;
        break;
    case 0x0B:
        asked(fn, 0);
        r->cx = (uint16_t)g_mick_x;
        r->dx = (uint16_t)g_mick_y;
        g_handed += (uint32_t)(g_mick_x < 0 ? -g_mick_x : g_mick_x)
                  + (uint32_t)(g_mick_y < 0 ? -g_mick_y : g_mick_y);
        g_mick_x = g_mick_y = 0;
        break;
    case 0x0C:
        asked(fn, "an event handler");
        g_hmask = r->cx; g_hsel = r->es; g_hoff = r->off; g_hpm = r->pm;
        g_hpend = 0;
        break;
    case 0x14: {                                /* swap: the old comes back */
        uint16_t m = g_hmask, sel = g_hsel;
        uint32_t off = g_hoff;
        asked(fn, "an event handler");
        g_hmask = r->cx; g_hsel = r->es; g_hoff = r->off; g_hpm = r->pm;
        g_hpend = 0;
        r->cx = m; r->es = sel; r->off = off;
        break;
    }
    case 0x18:
        asked(fn, "an alternate event handler, accepted and never called");
        break;
    case 0x0F:
        asked(fn, 0);
        if (r->cx) g_rx = r->cx;
        if (r->dx) g_ry = r->dx;
        break;
    case 0x10:                                  /* hide inside an area */
        asked(fn, 0);
        g_ex_l = sorted_min((int16_t)r->cx, (int16_t)r->si);
        g_ex_r = sorted_max((int16_t)r->cx, (int16_t)r->si);
        g_ex_t = sorted_min((int16_t)r->dx, (int16_t)r->di);
        g_ex_b = sorted_max((int16_t)r->dx, (int16_t)r->di);
        g_ex_on = 1;
        g_gen++;
        break;
    case 0x13: asked(fn, 0); break;
    case 0x1A:
        asked(fn, 0);
        g_sens[0] = r->bx; g_sens[1] = r->cx; g_sens[2] = r->dx;
        break;
    case 0x1B:
        asked(fn, 0);
        r->bx = g_sens[0]; r->cx = g_sens[1]; r->dx = g_sens[2];
        break;
    case 0x15: asked(fn, 0); r->bx = (uint16_t)sizeof(struct mstate); break;
    case 0x16:
        asked(fn, 0);
        if (g_nsaved == 2) g_saved[0] = g_saved[1];
        state_save(&g_saved[g_nsaved == 2 ? 1 : g_nsaved++]);
        break;
    case 0x17:
        asked(fn, 0);
        if (g_nsaved) state_load(&g_saved[--g_nsaved]);
        break;
    case 0x1D: asked(fn, 0); g_page = r->bx; break;
    case 0x1E: asked(fn, 0); r->bx = g_page; break;
    case 0x24:                                  /* version 6.26, PS/2 */
        asked(fn, 0);
        r->bx = 0x0626;
        r->cx = 0x0400;
        break;
    default:
        asked(fn, "not answered");
        break;
    }
    irq_restore(f);
}

uint32_t dosmouse_gen(void) { return g_gen; }

static int shown(void)
{
    if (g_cursor < 0 || !g_reset) return 0;
    if (g_ex_on && g_x >= g_ex_l && g_x <= g_ex_r && g_y >= g_ex_t && g_y <= g_ex_b)
        return 0;
    return 1;
}

int dosmouse_text(int cols, int col, int row, uint8_t *ch, uint8_t *at)
{
    uint16_t cell;

    if (!shown() || cols <= 0) return 0;
    if (col != g_x * cols / 640 || row != g_y / 8) return 0;
    cell = (uint16_t)(*at << 8 | *ch);
    cell = (uint16_t)((cell & g_tscreen) ^ g_tcursor);
    *ch = (uint8_t)cell;
    *at = (uint8_t)(cell >> 8);
    return 1;
}

/* What is under the pointer while it is on a frame. */
static uint8_t  g_under[16 * 16];
static uint8_t *g_under_frame;
static int      g_under_x, g_under_y, g_under_w, g_under_h;

void dosmouse_draw(uint8_t *frame, int w, int h, uint8_t colour)
{
    int px, py, r, c;

    g_under_frame = 0;
    if (!shown() || !frame || w <= 0 || h <= 0) return;
    px = w < 640 ? (int)(g_x * w / 640) : (int)g_x;
    py = (int)g_y;
    px -= g_hotx;
    py -= g_hoty;
    g_under_frame = frame;
    g_under_x = px;
    g_under_y = py;
    g_under_w = w;
    for (r = 0; r < 16; r++) {
        int y = py + r;
        if (y < 0 || y >= h) continue;
        for (c = 0; c < 16; c++) {
            int x = px + c;
            uint8_t *p, v;
            if (x < 0 || x >= w) continue;
            p = frame + y * w + x;
            g_under[r * 16 + c] = *p;
            v = *p;
            if (!(g_and[r] & (0x8000 >> c))) v = 0;
            if (g_xor[r] & (0x8000 >> c)) v ^= colour;
            *p = v;
        }
    }
    g_under_h = h;
}

void dosmouse_undraw(void)
{
    int r, c;

    if (!g_under_frame) return;
    for (r = 0; r < 16; r++) {
        int y = g_under_y + r;
        if (y < 0 || y >= g_under_h) continue;
        for (c = 0; c < 16; c++) {
            int x = g_under_x + c;
            if (x < 0 || x >= g_under_w) continue;
            g_under_frame[y * g_under_w + x] = g_under[r * 16 + c];
        }
    }
    g_under_frame = 0;
}

/*
 * Arithmetic, on the driver's own state - the motion fed in as the
 * interrupt would and the answers read back as a program would. Every
 * expected value is worked out from the documented defaults rather than
 * read off a run: the ratio is 8 mickeys per 8 pixels across and 16 down.
 */
int dosmouse_event(struct dosmouse_regs *r)
{
    uint64_t f = irq_save();
    int32_t x, y;

    if (!g_hpend || !g_hmask || (!g_hsel && !g_hoff)) {
        irq_restore(f);
        return 0;
    }
    report_x(&x, &y);
    r->ax = g_hpend;
    r->bx = (uint16_t)g_buttons;
    r->cx = (uint16_t)x;
    r->dx = (uint16_t)y;
    r->si = (uint16_t)g_mick_x;
    r->di = (uint16_t)g_mick_y;
    r->es = g_hsel;
    r->off = g_hoff;
    r->pm = g_hpm;
    g_hpend = 0;
    irq_restore(f);
    return 1;
}

void dosmouse_selftest(void)
{
    struct dosmouse_regs r;
    int score = 0, bits = 0;

#define CALL(a, b, c, d) (r.ax = (a), r.bx = (b), r.cx = (c), r.dx = (d), \
                          r.si = r.di = 0, r.shape = 0, dosmouse_int33(&r))
#define CHECK(cond) do { if (cond) score |= 1 << bits; bits++; } while (0)

    dosmouse_start();
    dosmouse_mode(0x13);

    CALL(0, 0, 0, 0);                           /* 0: installed, 2 buttons */
    CHECK(r.ax == 0xFFFF && r.bx == 2);
    CALL(3, 0, 0, 0);                           /* 1: centred, 640 by 200  */
    CHECK(r.bx == 0 && r.cx == 320 && r.dx == 100);

    dosmouse_motion(10, 10, 0);                 /* 2: 10 across, 5 down    */
    CALL(3, 0, 0, 0);
    CHECK(r.cx == 330 && r.dx == 105);
    CALL(0x0B, 0, 0, 0);                        /* 3: mickeys, then reset  */
    CHECK(r.cx == 10 && r.dx == 10);
    CALL(0x0B, 0, 0, 0);
    CHECK(r.cx == 0 && r.dx == 0);              /* 4 */

    dosmouse_motion(-1, -1, 0);                 /* 5: half a pixel down    */
    dosmouse_motion(-1, -1, 0);                 /*    is kept, not lost    */
    CALL(3, 0, 0, 0);
    CHECK(r.cx == 328 && r.dx == 104);
    CALL(0x0B, 0, 0, 0);                        /* 6: negative mickeys     */
    CHECK((int16_t)r.cx == -2 && (int16_t)r.dx == -2);

    dosmouse_motion(5000, 5000, 0);             /* 7: clamped to the range */
    CALL(3, 0, 0, 0);
    CHECK(r.cx == 639 && r.dx == 199);

    CALL(7, 0, 100, 50);                        /* 8: ranges, reversed too */
    CALL(8, 0, 80, 20);
    CALL(3, 0, 0, 0);
    CHECK(r.cx == 100 && r.dx == 80);
    CALL(4, 0, 0, 0);                           /* 9: set position clamps  */
    CALL(3, 0, 0, 0);
    CHECK(r.cx == 50 && r.dx == 20);

    dosmouse_motion(0, 0, 1);                   /* 10: a left press        */
    dosmouse_motion(0, 0, 0);
    dosmouse_motion(0, 0, 1);
    CALL(5, 0, 0, 0);
    CHECK(r.ax == 1 && r.bx == 2 && r.cx == 50 && r.dx == 20);
    CALL(5, 0, 0, 0);                           /* 11: count cleared       */
    CHECK(r.bx == 0);
    CALL(6, 0, 0, 0);                           /* 12: one release         */
    CHECK(r.bx == 1);
    CALL(3, 0, 0, 0);                           /* 13: the button is down  */
    CHECK(r.bx == 1);

    CALL(0x0F, 0, 16, 16);                      /* 14: a slower ratio      */
    CALL(4, 0, 60, 30);
    CALL(7, 0, 0, 639);
    CALL(8, 0, 0, 199);
    dosmouse_motion(0, 0, 0);
    dosmouse_motion(8, 8, 0);
    CALL(3, 0, 0, 0);
    CHECK(r.cx == 64 && r.dx == 34);

    dosmouse_mode(3);                           /* 15: text reports a cell */
    CALL(0, 0, 0, 0);
    dosmouse_motion(11, 22, 0);
    CALL(3, 0, 0, 0);
    CHECK(r.cx == 328 && r.dx == 104);

    dosmouse_mode(0x12);                        /* 16: 480 lines           */
    CALL(0, 0, 0, 0);
    CALL(3, 0, 0, 0);
    CHECK(r.cx == 320 && r.dx == 240);

    CALL(0x24, 0, 0, 0);                        /* 17: version             */
    CHECK(r.bx == 0x0626);

    {
        /* The pointer on a 320 by 200 frame of colour 7, at virtual
           (100, 50) - pixel (50, 50): the arrow's tip black, the white
           inside nought XOR 0Fh, a clear pixel untouched, and all of it
           put back. */
        static uint8_t fr[320 * 200];
        static const uint8_t sh[64] = {
            0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
            0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
            0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
            0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
            0x00, 0x80,                         /* row 0: the left pixel */
        };
        uint8_t ch = 'A', at = 0x07;
        int i, back = 1;

        for (i = 0; i < 320 * 200; i++) fr[i] = 7;
        dosmouse_mode(0x13);
        CALL(0, 0, 0, 0);
        CALL(1, 0, 0, 0);
        CALL(4, 0, 100, 50);
        dosmouse_draw(fr, 320, 200, 0x0F);      /* 18: the arrow's pixels  */
        CHECK(fr[50 * 320 + 50] == 0 && fr[52 * 320 + 51] == 15
              && fr[50 * 320 + 60] == 7);
        dosmouse_undraw();                      /* 19: and put back        */
        for (i = 0; i < 320 * 200; i++) if (fr[i] != 7) back = 0;
        CHECK(back);
        CALL(2, 0, 0, 0);                       /* 20: hidden, not drawn   */
        dosmouse_draw(fr, 320, 200, 0x0F);
        CHECK(fr[50 * 320 + 50] == 7);
        dosmouse_undraw();
        CALL(1, 0, 0, 0);                       /* 21: a program's shape,  */
        r.ax = 9; r.bx = 2; r.cx = 3; r.dx = 0; /*     hotspot (2, 3)      */
        r.si = r.di = 0; r.shape = sh;
        dosmouse_int33(&r);
        dosmouse_draw(fr, 320, 200, 0x0F);
        CHECK(fr[47 * 320 + 48] == (7 ^ 15) && fr[50 * 320 + 50] == 7);
        dosmouse_undraw();
        dosmouse_mode(3);                       /* 22: text, the attribute */
        CALL(0, 0, 0, 0);                       /*     inverted            */
        CALL(1, 0, 0, 0);
        CALL(4, 0, 80, 16);
        CHECK(dosmouse_text(80, 10, 2, &ch, &at) && ch == 'A' && at == 0x70
              && !dosmouse_text(80, 11, 2, &ch, &at));
    }

    dosmouse_start();
    kprintf("dosmouse: selftest %s, %d of %d\n",
            score == (1 << bits) - 1 ? "OK" : "WRONG", score, (1 << bits) - 1);
#undef CALL
#undef CHECK
}
