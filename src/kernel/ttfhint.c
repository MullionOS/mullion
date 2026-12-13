/*
 * ttfhint.c - the TrueType bytecode interpreter: hinting.
 *
 * A TrueType font carries programs as well as outlines. The font program
 * (fpgm) defines functions; the control value program (prep) runs once
 * per size and scales the control values - the stem widths and heights
 * the designer wants kept equal - and the glyph program moves each
 * glyph's points so that its stems land on whole pixels and come out
 * the same width everywhere. Without it a ten pixel letter is wherever
 * the scaling happens to put it, which at bilevel is a lottery of
 * missing serifs and stems one pixel wide in one letter and two in the
 * next. 3.1's rasteriser ran these programs, and this is ours.
 *
 * WRITTEN FROM THE SPECIFICATION - the TrueType instruction set as Apple
 * and Microsoft published it. Checked against FreeType's version 35
 * interpreter run as a black box on the host (tools/hintcheck.sh), on
 * the terms fontTools checks ttf.c: a second implementation of the same
 * document, never read.
 *
 * THE NUMBERS. Coordinates are 26.6 fixed point pixels, vectors 2.14,
 * the scale from font units 16.16. The kernel touches no floating
 * point register, and nothing here needs one.
 *
 * A FONT IS UNTRUSTED INPUT, and here it is CODE. Every stack access,
 * point, control value, storage slot, function and jump is checked; a
 * program is allowed a bounded number of instructions and calls; and a
 * program that fails leaves the glyph drawn unhinted rather than wrong.
 */

#include "ttf.h"
#include "kalloc.h"
#include "serial.h"

static uint16_t rd16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }
static int16_t rds16(const uint8_t *p) { return (int16_t)rd16(p); }

/* ------------------------------------------------------------------ */
/* Fixed point                                                         */
/* ------------------------------------------------------------------ */

/* a * b / c, rounded to nearest, symmetric about zero. */
static int32_t muldiv(int32_t a, int32_t b, int32_t c)
{
    int64_t x = (int64_t)a * b;
    int s = 0;

    if (c == 0) return 0x7FFFFFFF;
    if (x < 0) { x = -x; s = 1; }
    if (c < 0) { c = -c; s ^= 1; }
    x = (x + c / 2) / c;
    if (x > 0x7FFFFFFF) x = 0x7FFFFFFF;
    return s ? -(int32_t)x : (int32_t)x;
}

/* The same without rounding: what DIV is, truncated toward zero. */
static int32_t muldiv_t(int32_t a, int32_t b, int32_t c)
{
    int64_t x = (int64_t)a * b;
    int s = 0;

    if (x < 0) { x = -x; s = 1; }
    if (c < 0) { c = -c; s ^= 1; }
    x = x / c;
    if (x > 0x7FFFFFFF) x = 0x7FFFFFFF;
    return s ? -(int32_t)x : (int32_t)x;
}

/* 16.16 multiply, rounded half away from zero. */
static int32_t mulfix(int32_t a, int32_t b)
{
    int64_t x = (int64_t)a * b;
    int s = x < 0;

    if (s) x = -x;
    x = (x + 0x8000) >> 16;
    return s ? -(int32_t)x : (int32_t)x;
}

/* A vector of 26.6 against a unit vector in 2.14, half away from nought. */
static int32_t dot14(int32_t ax, int32_t ay, int32_t bx, int32_t by)
{
    int64_t m = (int64_t)ax * bx + (int64_t)ay * by;

    return (int32_t)((m + 0x2000 - (m < 0)) >> 14);
}

static int32_t mul14(int32_t a, int32_t b)
{
    int64_t m = (int64_t)a * b;

    return (int32_t)((m + 0x2000 - (m < 0)) >> 14);
}

static uint32_t isqrt64(uint64_t v)
{
    uint64_t r = 0, bit = (uint64_t)1 << 62;

    while (bit > v) bit >>= 2;
    while (bit) {
        if (v >= r + bit) { v -= r + bit; r = (r >> 1) + bit; }
        else r >>= 1;
        bit >>= 2;
    }
    return (uint32_t)r;
}

static int32_t pix_round(int32_t v) { return (v + 32) & -64; }

/* ------------------------------------------------------------------ */
/* State                                                               */
/* ------------------------------------------------------------------ */

enum { R_GRID, R_HALF, R_DOUBLE, R_DOWN, R_UP, R_OFF, R_SUPER, R_SUPER45 };

struct gstate {
    int16_t pvx, pvy, fvx, fvy, dvx, dvy;      /* 2.14 unit vectors */
    int32_t rp0, rp1, rp2;
    int     gep0, gep1, gep2;                  /* which zone each zp is */
    int32_t loop;
    int32_t min_dist;
    int     round;
    int32_t period, phase, threshold;          /* SROUND's, in 26.6 */
    int32_t cvt_cutin, sw_cutin, sw_value;
    int32_t delta_base, delta_shift;
    int     auto_flip;
    int     instruct_control;
    int32_t scan_control, scan_type;
};

/*
 * A zone is a set of points. Zone 0 is the twilight zone, points that
 * exist only while the programs run; zone 1 is the glyph, with four
 * phantom points after its own - the origin, the advance, and their
 * vertical pair - so that a program can fit the advance width too.
 * `ux` and `uy` are the points in font units, which the original
 * distances are measured in where they exist.
 */
struct zone {
    int      n, nreal;
    int32_t *ox, *oy, *cx, *cy;
    int32_t *ux, *uy;
    uint8_t *on, *tf;                          /* touched: 1 x, 2 y */
    uint16_t *end;
    int      ncont;
};

struct def {
    const uint8_t *code;
    uint32_t len, start;
    int      ok;
};

/*
 * EVERYTHING THAT IS ONE SIZE OF ONE FACE. The font program and the
 * control value program run once, when the size is first asked for; what
 * they leave - the scaled control values, the storage, the functions, the
 * twilight points and the graphics state - is put back before every
 * glyph, so a glyph comes out the same whatever was drawn before it.
 */
struct inst {
    const struct ttf *f;
    int      ppem;
    int      state;                            /* 1 ready, -1 no hinting */
    int32_t  scale;                            /* font units to 26.6 */
    int32_t *cvt, *cvt0;  int ncvt;            /* working, after prep */
    int32_t *store, *store0; int nstore;
    struct def *fdefs;    int nfdefs;
    struct def *idefs;                         /* 256, or NULL */
    int32_t *stack;       int nstack;
    int32_t *tw;          int ntw;             /* ox oy cx cy, working */
    int32_t *tw0;                              /* the same after prep */
    uint8_t *twon, *twtf;
    struct gstate gs;                          /* after prep */
    unsigned long last;
};

#define NINST     12
#define MAXCALL   32
#define MAXSTEPS  2000000L

static struct inst g_inst[NINST];
static unsigned long g_clock;
static int g_complaints;
#ifdef HINT_TRACE
int g_trace;
#endif

struct frame {
    const uint8_t *code;
    uint32_t len, ret, start;
    int32_t count;
};

struct exec {
    struct inst *in;
    struct gstate gs;
    struct zone z[2];
    struct zone *zp0, *zp1, *zp2;
    int32_t *st;   int sp, smax;
    int32_t *cvt;  int ncvt;
    int32_t *store; int nstore;
    const uint8_t *code;
    uint32_t len, ip;
    struct frame fr[MAXCALL];
    int      ncall;
    long     steps;
    int      in_prep;
    int32_t  fdotp;
    int      ppem;
    const char *why;
};

static void complain(struct exec *e, const char *what)
{
    if (g_complaints >= 20) return;
    g_complaints++;
    kprintf("ttfhint: %d ppem: %s at %u, so the glyph is drawn unhinted\n",
            e->ppem, what, e->ip);
}

/* The freedom vector against the projection vector, which every move
   divides by. Nearly perpendicular would move a point a mile; 3.1's
   rasteriser and every one since treat that as moving it along the
   projection vector instead. */
static void update_fdotp(struct exec *e)
{
    int32_t d = (int32_t)(((int64_t)e->gs.fvx * e->gs.pvx +
                           (int64_t)e->gs.fvy * e->gs.pvy) >> 14);

    if (d > -0x400 && d < 0x400) d = 0x4000;
    e->fdotp = d;
}

static void set_zps(struct exec *e)
{
    e->zp0 = &e->z[e->gs.gep0];
    e->zp1 = &e->z[e->gs.gep1];
    e->zp2 = &e->z[e->gs.gep2];
}

static void gs_default(struct gstate *g)
{
    int i;

    for (i = 0; i < (int)sizeof(*g); i++) ((uint8_t *)g)[i] = 0;
    g->pvx = g->fvx = g->dvx = 0x4000;
    g->gep0 = g->gep1 = g->gep2 = 1;
    g->loop = 1;
    g->min_dist = 64;
    g->round = R_GRID;
    g->cvt_cutin = 68;                          /* 17/16 of a pixel */
    g->delta_base = 9;
    g->delta_shift = 3;
    g->auto_flip = 1;
}

/* ------------------------------------------------------------------ */
/* Projection, moving and rounding                                     */
/* ------------------------------------------------------------------ */

static int32_t proj(struct exec *e, int32_t dx, int32_t dy)
{
    return dot14(dx, dy, e->gs.pvx, e->gs.pvy);
}

static int32_t dproj(struct exec *e, int32_t dx, int32_t dy)
{
    return dot14(dx, dy, e->gs.dvx, e->gs.dvy);
}

/* Where point p of zone z is now, along the projection vector, measured
   from point q of zone y. */
static int32_t cur_dist(struct exec *e, struct zone *z, int p,
                        struct zone *y, int q)
{
    return proj(e, z->cx[p] - y->cx[q], z->cy[p] - y->cy[q]);
}

/* And where it was in the original outline, along the dual projection
   vector - in font units and then scaled where both points have them,
   which keeps a distance from collecting two roundings. */
static int32_t org_dist(struct exec *e, struct zone *z, int p,
                        struct zone *y, int q)
{
    if (z->ux && y->ux)
        return mulfix(dproj(e, z->ux[p] - y->ux[q], z->uy[p] - y->uy[q]),
                      e->in->scale);
    return dproj(e, z->ox[p] - y->ox[q], z->oy[p] - y->oy[q]);
}

static void move_pt(struct exec *e, struct zone *z, int p, int32_t d,
                    int touch)
{
    if (e->gs.fvx) {
        z->cx[p] += muldiv(d, e->gs.fvx, e->fdotp);
        if (touch) z->tf[p] |= 1;
    }
    if (e->gs.fvy) {
        z->cy[p] += muldiv(d, e->gs.fvy, e->fdotp);
        if (touch) z->tf[p] |= 2;
    }
}

static int32_t round_super(struct exec *e, int32_t d, int is45)
{
    int32_t v;

    if (d >= 0) {
        v = d - e->gs.phase + e->gs.threshold;
        v = is45 ? (v / e->gs.period) * e->gs.period : (v & -e->gs.period);
        v += e->gs.phase;
        if (v < 0) v = e->gs.phase;
    } else {
        v = e->gs.threshold - e->gs.phase - d;
        v = is45 ? (v / e->gs.period) * e->gs.period : (v & -e->gs.period);
        v = -v - e->gs.phase;
        if (v > 0) v = -e->gs.phase;
    }
    return v;
}

/* A distance rounded by the round state, keeping its sign: a positive
   distance never rounds to a negative one, which is what lets a stem be
   rounded without turning inside out. */
static int32_t rnd(struct exec *e, int32_t d)
{
    int32_t v, a = d < 0 ? -d : d;

    switch (e->gs.round) {
    case R_GRID:   v = (a + 32) & -64;          break;
    case R_HALF:   v = (a & -64) + 32;          break;
    case R_DOUBLE: v = (a + 16) & -32;          break;
    case R_DOWN:   v = a & -64;                 break;
    case R_UP:     v = (a + 63) & -64;          break;
    case R_SUPER:  return round_super(e, d, 0);
    case R_SUPER45: return round_super(e, d, 1);
    default:       return d;
    }
    return d < 0 ? -v : v;
}

static void super_round(struct exec *e, int32_t base, int32_t sel)
{
    int32_t period;

    switch (sel & 0xC0) {
    case 0x00: period = base / 2; break;
    case 0x80: period = base * 2; break;
    default:   period = base;     break;
    }
    e->gs.period = period;
    switch (sel & 0x30) {
    case 0x00: e->gs.phase = 0; break;
    case 0x10: e->gs.phase = period / 4; break;
    case 0x20: e->gs.phase = period / 2; break;
    default:   e->gs.phase = period * 3 / 4; break;
    }
    if ((sel & 0x0F) == 0) e->gs.threshold = period - 1;
    else e->gs.threshold = ((sel & 0x0F) - 4) * period / 8;

    /* The base is in 26.6 shifted up eight more bits, so the half of 45
       and its quarters are not rounded away before they are used. */
    e->gs.period >>= 8;
    e->gs.phase >>= 8;
    e->gs.threshold >>= 8;
    if (e->gs.period < 1) e->gs.period = 1;
}

/* A unit vector along dx, dy, in 2.14 - the x axis for no vector at all,
   which is what a program asking for the line between two points that
   coincide gets. */
static int16_t unit_part(int64_t d, int64_t len)
{
    int64_t v = d < 0 ? -d : d;

    v = ((v << 28) + len / 2) / len;
    return (int16_t)(d < 0 ? -v : v);
}

static void unit(int32_t dx, int32_t dy, int16_t *vx, int16_t *vy)
{
    int64_t x = dx, y = dy, len;

    if (!x && !y) { *vx = 0x4000; *vy = 0; return; }
    /* The length to fourteen more bits than the vector, so the 2.14
       result is rounded once and from the exact value. */
    while ((x < 0 ? -x : x) > 0x7FFF || (y < 0 ? -y : y) > 0x7FFF) {
        x /= 2;
        y /= 2;
    }
    len = isqrt64((uint64_t)(x * x + y * y) << 28);
    if (!len) { *vx = 0x4000; *vy = 0; return; }
    *vx = unit_part(x, len);
    *vy = unit_part(y, len);
}

/* ------------------------------------------------------------------ */
/* Walking the code                                                    */
/* ------------------------------------------------------------------ */

/* How long the instruction at ip is, or -1 if it runs off the range. */
static int op_len(const uint8_t *code, uint32_t len, uint32_t ip)
{
    uint8_t op = code[ip];
    uint32_t n = 1;

    if (op == 0x40) {
        if (ip + 1 >= len) return -1;
        n = 2 + code[ip + 1];
    } else if (op == 0x41) {
        if (ip + 1 >= len) return -1;
        n = 2 + 2u * code[ip + 1];
    } else if (op >= 0xB0 && op <= 0xB7) {
        n = 1 + (op - 0xAF);
    } else if (op >= 0xB8 && op <= 0xBF) {
        n = 1 + 2u * (op - 0xB7);
    }
    return ip + n <= len ? (int)n : -1;
}

/* Past the ENDF that closes a definition begun at ip. A definition
   inside one is refused, which is what the specification asks. */
static int skip_def(struct exec *e)
{
    while (e->ip < e->len) {
        uint8_t op = e->code[e->ip];
        int n = op_len(e->code, e->len, e->ip);

        if (n < 0) return -1;
        e->ip += (uint32_t)n;
        if (op == 0x2D) return 0;
        if (op == 0x2C || op == 0x89) return -1;
    }
    return -1;
}

/* Past the ELSE or EIF that matches, from just after an IF or ELSE.
   An ELSE stops the skip only when the IF is false. */
static int skip_cond(struct exec *e, int to_else)
{
    int depth = 1;

    while (e->ip < e->len) {
        uint8_t op = e->code[e->ip];
        int n = op_len(e->code, e->len, e->ip);

        if (n < 0) return -1;
        e->ip += (uint32_t)n;
        if (op == 0x58) depth++;
        else if (op == 0x1B && depth == 1 && to_else) return 0;
        else if (op == 0x59 && --depth == 0) return 0;
    }
    return -1;
}

/* ------------------------------------------------------------------ */
/* IUP                                                                 */
/* ------------------------------------------------------------------ */

/* The untouched points from a to b, between touched points r1 and r2:
   interpolated where they lay between them in the original outline,
   shifted with the nearer one where they lay outside. */
static void iup_span(struct zone *z, int axis, int a, int b, int r1, int r2)
{
    int32_t *cur = axis ? z->cy : z->cx;
    int32_t *org = axis ? z->oy : z->ox;
    int32_t *us = z->ux ? (axis ? z->uy : z->ux) : org;
    int32_t o1, o2, c1, c2, d1, d2, k;
    int p;

    if (a > b) return;
    if (us[r1] > us[r2]) { int t = r1; r1 = r2; r2 = t; }
    o1 = us[r1]; o2 = us[r2];
    c1 = cur[r1]; c2 = cur[r2];
    d1 = c1 - org[r1]; d2 = c2 - org[r2];

    /* The ratio as a 16.16 number once, and each point by it: two
       roundings rather than one, which is how the interpreters fonts
       were tested on did it, so a point lands where they put it. */
    k = o1 == o2 ? 0 : muldiv(c2 - c1, 0x10000, o2 - o1);
    for (p = a; p <= b; p++) {
        int32_t x = org[p];

        if (x <= org[r1]) cur[p] = x + d1;
        else if (x >= org[r2]) cur[p] = x + d2;
        else if (c1 == c2 || o1 == o2) cur[p] = c1;
        else cur[p] = c1 + mulfix(us[p] - o1, k);
    }
}

static void iup(struct zone *z, int axis)
{
    uint8_t mask = axis ? 2 : 1;
    int c, first = 0;

    for (c = 0; c < z->ncont; c++) {
        int last = z->end[c], t0 = -1, t, i;

        if (last >= z->nreal || last < first) return;
        for (i = first; i <= last; i++)
            if (z->tf[i] & mask) { t0 = i; break; }
        if (t0 < 0) { first = last + 1; continue; }

        t = t0;
        for (i = t0 + 1; i <= last; i++)
            if (z->tf[i] & mask) {
                iup_span(z, axis, t + 1, i - 1, t, i);
                t = i;
            }
        if (t == t0) {
            /* One touched point: the contour moves with it. */
            int32_t *cur = axis ? z->cy : z->cx;
            int32_t *org = axis ? z->oy : z->ox;
            int32_t d = cur[t0] - org[t0];

            for (i = first; i <= last; i++)
                if (i != t0) cur[i] = org[i] + d;
        } else {
            iup_span(z, axis, t + 1, last, t, t0);
            iup_span(z, axis, first, t0 - 1, t, t0);
        }
        first = last + 1;
    }
}

/* ------------------------------------------------------------------ */
/* The interpreter                                                     */
/* ------------------------------------------------------------------ */

#define FAIL(s) do { e->why = (s); return -1; } while (0)
#define NEED(k) do { if (e->sp < (k)) FAIL("stack underflow"); } while (0)
#define POP()   (e->st[--e->sp])
#define PUSH(v) do { if (e->sp >= e->smax) FAIL("stack overflow"); \
                     e->st[e->sp++] = (int32_t)(v); } while (0)
#define BADPT(z, p) ((p) < 0 || (p) >= (z)->n)

/*
 * **A REFERENCE TO A POINT, A CONTROL VALUE OR A STORAGE SLOT THAT IS NOT
 * THERE SKIPS THE ONE INSTRUCTION**, its arguments taken off the stack as
 * if it had run, and a read of one answers nought. Fonts carry such
 * references - Liberation Mono's quaver interpolates against points 32
 * and 33 of a glyph that has 32 - and the rasterisers they were tested
 * on passed over them; failing the glyph instead would draw it unhinted
 * at every size for one dead instruction. What stays fatal is what
 * leaves the program unable to go on: the stack, a call, a jump.
 */
#define DROP_LOOP() do { e->sp -= e->gs.loop; e->gs.loop = 1; } while (0)

/* The displacement SHP, SHC and SHZ shift by: how far the reference
   point has moved, along the projection vector. */
static int shift_ref(struct exec *e, int a, struct zone **rz, int *rp,
                     int32_t *dx, int32_t *dy)
{
    struct zone *z = a ? e->zp0 : e->zp1;
    int p = a ? e->gs.rp1 : e->gs.rp2;
    int32_t d;

    if (BADPT(z, p)) return -1;
    d = proj(e, z->cx[p] - z->ox[p], z->cy[p] - z->oy[p]);
    *dx = e->gs.fvx ? muldiv(d, e->gs.fvx, e->fdotp) : 0;
    *dy = e->gs.fvy ? muldiv(d, e->gs.fvy, e->fdotp) : 0;
    *rz = z;
    *rp = p;
    return 0;
}

static void shift_pt(struct exec *e, struct zone *z, int p, int32_t dx,
                     int32_t dy, int touch)
{
    if (e->gs.fvx) { z->cx[p] += dx; if (touch) z->tf[p] |= 1; }
    if (e->gs.fvy) { z->cy[p] += dy; if (touch) z->tf[p] |= 2; }
}

static int run(struct exec *e, const uint8_t *code, uint32_t len)
{
    e->code = code;
    e->len = len;
    e->ip = 0;
    e->ncall = 0;
    e->steps = 0;

    for (;;) {
        uint8_t op;
        int n;
        uint32_t next;

        if (e->ip >= e->len) {
            if (e->ncall) FAIL("a function ran off its end");
            return 0;
        }
        if (++e->steps > MAXSTEPS) FAIL("too many instructions");

        op = e->code[e->ip];
#ifdef HINT_TRACE
        if (g_trace)
            kprintf("T %d %04x %02x sp=%d top=%d,%d,%d\n", e->ncall, e->ip, op,
                    e->sp, e->sp > 0 ? e->st[e->sp - 1] : 0,
                    e->sp > 1 ? e->st[e->sp - 2] : 0,
                    e->sp > 2 ? e->st[e->sp - 3] : 0);
#endif
        n = op_len(e->code, e->len, e->ip);
        if (n < 0) FAIL("an instruction runs off the program");
        next = e->ip + (uint32_t)n;

        switch (op) {
        case 0x00: case 0x01:                   /* SVTCA */
            e->gs.pvx = e->gs.fvx = e->gs.dvx = (op & 1) ? 0x4000 : 0;
            e->gs.pvy = e->gs.fvy = e->gs.dvy = (op & 1) ? 0 : 0x4000;
            update_fdotp(e);
            break;
        case 0x02: case 0x03:                   /* SPVTCA */
            e->gs.pvx = e->gs.dvx = (op & 1) ? 0x4000 : 0;
            e->gs.pvy = e->gs.dvy = (op & 1) ? 0 : 0x4000;
            update_fdotp(e);
            break;
        case 0x04: case 0x05:                   /* SFVTCA */
            e->gs.fvx = (op & 1) ? 0x4000 : 0;
            e->gs.fvy = (op & 1) ? 0 : 0x4000;
            update_fdotp(e);
            break;
        case 0x06: case 0x07:                   /* SPVTL */
        case 0x08: case 0x09:                   /* SFVTL */
        case 0x86: case 0x87: {                 /* SDPVTL */
            int32_t p1, p2, dx, dy;
            int16_t vx, vy;

            NEED(2);
            p1 = POP(); p2 = POP();
            if (BADPT(e->zp2, p1) || BADPT(e->zp1, p2)) break;
            dx = e->zp1->cx[p2] - e->zp2->cx[p1];
            dy = e->zp1->cy[p2] - e->zp2->cy[p1];
            if (op & 1) { int32_t t = dx; dx = -dy; dy = t; }
            unit(dx, dy, &vx, &vy);
            if (op <= 0x07) {
                e->gs.pvx = e->gs.dvx = vx;
                e->gs.pvy = e->gs.dvy = vy;
            } else if (op <= 0x09) {
                e->gs.fvx = vx;
                e->gs.fvy = vy;
            } else {
                e->gs.pvx = vx;
                e->gs.pvy = vy;
                dx = e->zp1->ox[p2] - e->zp2->ox[p1];
                dy = e->zp1->oy[p2] - e->zp2->oy[p1];
                if (op & 1) { int32_t t = dx; dx = -dy; dy = t; }
                unit(dx, dy, &e->gs.dvx, &e->gs.dvy);
            }
            update_fdotp(e);
            break;
        }
        case 0x0A: case 0x0B: {                 /* SPVFS, SFVFS */
            int32_t x, y;
            int16_t vx, vy;

            NEED(2);
            y = POP(); x = POP();
            unit((int16_t)x, (int16_t)y, &vx, &vy);
            if (op == 0x0A) {
                e->gs.pvx = e->gs.dvx = vx;
                e->gs.pvy = e->gs.dvy = vy;
            } else {
                e->gs.fvx = vx;
                e->gs.fvy = vy;
            }
            update_fdotp(e);
            break;
        }
        case 0x0C: PUSH(e->gs.pvx); PUSH(e->gs.pvy); break;     /* GPV */
        case 0x0D: PUSH(e->gs.fvx); PUSH(e->gs.fvy); break;     /* GFV */
        case 0x0E:                                              /* SFVTPV */
            e->gs.fvx = e->gs.pvx;
            e->gs.fvy = e->gs.pvy;
            update_fdotp(e);
            break;
        case 0x0F: {                            /* ISECT */
            int32_t b1, b0, a1, a0, p;
            int32_t dax, day, dbx, dby, dx, dy;
            int64_t den, num;

            NEED(5);
            b1 = POP(); b0 = POP(); a1 = POP(); a0 = POP(); p = POP();
            if (BADPT(e->zp2, p) || BADPT(e->zp1, a0) || BADPT(e->zp1, a1) ||
                BADPT(e->zp0, b0) || BADPT(e->zp0, b1)) break;
            dax = e->zp1->cx[a1] - e->zp1->cx[a0];
            day = e->zp1->cy[a1] - e->zp1->cy[a0];
            dbx = e->zp0->cx[b1] - e->zp0->cx[b0];
            dby = e->zp0->cy[b1] - e->zp0->cy[b0];
            dx = e->zp0->cx[b0] - e->zp1->cx[a0];
            dy = e->zp0->cy[b0] - e->zp1->cy[a0];

            /* The lines a0 + t(a1 - a0) and b0 + s(b1 - b0) meet at
               t = (d x db) / (da x db). Nearly parallel, the point goes
               to the middle of the four instead. */
            den = (int64_t)dax * dby - (int64_t)day * dbx;
            num = (int64_t)dx * dby - (int64_t)dy * dbx;
            {
                int64_t dotp = (int64_t)dax * dbx + (int64_t)day * dby;
                int64_t ad = den < 0 ? -den : den;
                int64_t ap = dotp < 0 ? -dotp : dotp;

                if (ad != 0 && 19 * ad > ap) {
                    e->zp2->cx[p] = e->zp1->cx[a0] +
                                    (int32_t)(num * dax / den);
                    e->zp2->cy[p] = e->zp1->cy[a0] +
                                    (int32_t)(num * day / den);
                } else {
                    e->zp2->cx[p] = (e->zp1->cx[a0] + e->zp1->cx[a1] +
                                     e->zp0->cx[b0] + e->zp0->cx[b1]) / 4;
                    e->zp2->cy[p] = (e->zp1->cy[a0] + e->zp1->cy[a1] +
                                     e->zp0->cy[b0] + e->zp0->cy[b1]) / 4;
                }
            }
            e->zp2->tf[p] |= 3;
            break;
        }
        case 0x10: NEED(1); e->gs.rp0 = POP(); break;   /* SRP0 */
        case 0x11: NEED(1); e->gs.rp1 = POP(); break;
        case 0x12: NEED(1); e->gs.rp2 = POP(); break;
        case 0x13: case 0x14: case 0x15: case 0x16: {   /* SZP0..2, SZPS */
            int32_t z;

            NEED(1);
            z = POP();
            if (z != 0 && z != 1) FAIL("zone");
            if (op == 0x13 || op == 0x16) e->gs.gep0 = z;
            if (op == 0x14 || op == 0x16) e->gs.gep1 = z;
            if (op == 0x15 || op == 0x16) e->gs.gep2 = z;
            set_zps(e);
            break;
        }
        case 0x17: {                            /* SLOOP */
            int32_t k;

            NEED(1);
            k = POP();
            if (k < 0) FAIL("SLOOP");
            e->gs.loop = k > 0xFFFF ? 0xFFFF : k;
            break;
        }
        case 0x18: e->gs.round = R_GRID; break;
        case 0x19: e->gs.round = R_HALF; break;
        case 0x1A: NEED(1); e->gs.min_dist = POP(); break;      /* SMD */
        case 0x1B:                              /* ELSE: the IF was true */
            e->ip = next;
            if (skip_cond(e, 0) != 0) FAIL("ELSE without EIF");
            continue;
        case 0x1C: {                            /* JMPR */
            int32_t off;

            NEED(1);
            off = POP();
            if ((int64_t)e->ip + off < 0 || (int64_t)e->ip + off > e->len)
                FAIL("JMPR");
            next = (uint32_t)((int64_t)e->ip + off);
            break;
        }
        case 0x1D: NEED(1); e->gs.cvt_cutin = POP(); break;
        case 0x1E: NEED(1); e->gs.sw_cutin = POP(); break;
        case 0x1F: NEED(1); e->gs.sw_value = mulfix(POP(), e->in->scale); break;
        case 0x20: { int32_t v; NEED(1); v = e->st[e->sp - 1]; PUSH(v); break; }
        case 0x21: NEED(1); e->sp--; break;
        case 0x22: e->sp = 0; break;
        case 0x23: {
            int32_t t;

            NEED(2);
            t = e->st[e->sp - 1];
            e->st[e->sp - 1] = e->st[e->sp - 2];
            e->st[e->sp - 2] = t;
            break;
        }
        case 0x24: { int32_t d = e->sp; PUSH(d); break; }      /* DEPTH */
        case 0x25: case 0x26: {                 /* CINDEX, MINDEX */
            int32_t k, v;

            NEED(1);
            k = POP();
            if (k <= 0 || k > e->sp) FAIL("CINDEX/MINDEX");
            v = e->st[e->sp - k];
            if (op == 0x26) {
                int i;

                for (i = e->sp - k; i < e->sp - 1; i++) e->st[i] = e->st[i + 1];
                e->st[e->sp - 1] = v;
            } else PUSH(v);
            break;
        }
        case 0x27: {                            /* ALIGNPTS */
            int32_t p2, p1, d;

            NEED(2);
            p2 = POP(); p1 = POP();
            if (BADPT(e->zp1, p1) || BADPT(e->zp0, p2)) break;
            d = cur_dist(e, e->zp0, p2, e->zp1, p1) / 2;
            move_pt(e, e->zp1, p1, d, 1);
            move_pt(e, e->zp0, p2, -d, 1);
            break;
        }
        case 0x29: {                            /* UTP */
            int32_t p;

            NEED(1);
            p = POP();
            if (BADPT(e->zp0, p)) break;
            if (e->gs.fvx) e->zp0->tf[p] &= (uint8_t)~1;
            if (e->gs.fvy) e->zp0->tf[p] &= (uint8_t)~2;
            break;
        }
        case 0x2A: case 0x2B: {                 /* LOOPCALL, CALL */
            int32_t fn, cnt = 1;
            struct def *d;

            NEED(op == 0x2A ? 2 : 1);
            fn = POP();
            if (op == 0x2A) cnt = POP();
            if (fn < 0 || fn >= e->in->nfdefs || !e->in->fdefs[fn].ok)
                FAIL("call to an undefined function");
            if (cnt <= 0) break;
            if (e->ncall >= MAXCALL) FAIL("calls nested too deep");
            d = &e->in->fdefs[fn];
            e->fr[e->ncall].code = e->code;
            e->fr[e->ncall].len = e->len;
            e->fr[e->ncall].ret = next;
            e->fr[e->ncall].start = d->start;
            e->fr[e->ncall].count = cnt;
            e->ncall++;
            e->code = d->code;
            e->len = d->len;
            e->ip = d->start;
            continue;
        }
        case 0x2C: case 0x89: {                 /* FDEF, IDEF */
            int32_t k;
            struct def *d;

            NEED(1);
            k = POP();
            if (op == 0x2C) {
                if (k < 0 || k >= e->in->nfdefs) FAIL("FDEF number");
                d = &e->in->fdefs[k];
            } else {
                if (k < 0 || k > 255 || !e->in->idefs) FAIL("IDEF");
                d = &e->in->idefs[k];
            }
            d->code = e->code;
            d->len = e->len;
            d->start = next;
            d->ok = 1;
            e->ip = next;
            if (skip_def(e) != 0) FAIL("a definition with no ENDF");
            continue;
        }
        case 0x2D: {                            /* ENDF */
            struct frame *f;

            if (!e->ncall) FAIL("ENDF outside a function");
            f = &e->fr[e->ncall - 1];
            if (--f->count > 0) { e->ip = f->start; continue; }
            e->code = f->code;
            e->len = f->len;
            e->ip = f->ret;
            e->ncall--;
            continue;
        }
        case 0x2E: case 0x2F: {                 /* MDAP */
            int32_t p, d = 0;

            NEED(1);
            p = POP();
            if (BADPT(e->zp0, p)) break;
            if (op & 1) {
                int32_t c = proj(e, e->zp0->cx[p], e->zp0->cy[p]);

                d = rnd(e, c) - c;
            }
            move_pt(e, e->zp0, p, d, 1);
            e->gs.rp0 = e->gs.rp1 = p;
            break;
        }
        case 0x30: case 0x31:                   /* IUP: 30 y, 31 x */
            iup(&e->z[1], op == 0x30);
            break;
        case 0x32: case 0x33: {                 /* SHP */
            struct zone *rz;
            int rp;
            int32_t dx, dy;

            NEED(e->gs.loop);
            if (shift_ref(e, op & 1, &rz, &rp, &dx, &dy) != 0) { DROP_LOOP(); break; }
            while (e->gs.loop > 0) {
                int32_t p = POP();

                if (!BADPT(e->zp2, p)) shift_pt(e, e->zp2, p, dx, dy, 1);
                e->gs.loop--;
            }
            e->gs.loop = 1;
            break;
        }
        case 0x34: case 0x35: {                 /* SHC */
            struct zone *rz;
            int rp, i, first;
            int32_t c, dx, dy;

            NEED(1);
            c = POP();
            if (shift_ref(e, op & 1, &rz, &rp, &dx, &dy) != 0) break;
            if (c < 0 || c >= e->z[1].ncont) break;
            first = c ? e->z[1].end[c - 1] + 1 : 0;
            for (i = first; i <= e->z[1].end[c]; i++) {
                if (BADPT(e->zp2, i)) break;
                if (rz == e->zp2 && i == rp) continue;
                shift_pt(e, e->zp2, i, dx, dy, 1);
            }
            break;
        }
        case 0x36: case 0x37: {                 /* SHZ */
            struct zone *rz, *z;
            int rp, i, lim;
            int32_t k, dx, dy;

            NEED(1);
            k = POP();
            if (k != 0 && k != 1) FAIL("SHZ zone");
            if (shift_ref(e, op & 1, &rz, &rp, &dx, &dy) != 0) break;
            z = &e->z[k];
            lim = k ? z->nreal : z->n;          /* not the phantoms */
            for (i = 0; i < lim; i++) {
                if (rz == z && i == rp) continue;
                shift_pt(e, z, i, dx, dy, 0);
            }
            break;
        }
        case 0x38: {                            /* SHPIX */
            int32_t d, dx, dy;

            NEED(1);
            d = POP();
            dx = mul14(d, e->gs.fvx);
            dy = mul14(d, e->gs.fvy);
            NEED(e->gs.loop);
            while (e->gs.loop > 0) {
                int32_t p = POP();

                if (!BADPT(e->zp2, p)) shift_pt(e, e->zp2, p, dx, dy, 1);
                e->gs.loop--;
            }
            e->gs.loop = 1;
            break;
        }
        case 0x39: {                            /* IP */
            int32_t r1 = e->gs.rp1, r2 = e->gs.rp2, orange, crange;
            /* The original distances as a RATIO, so in font units where
               all three zones have them: the scale cancels, and with it
               a rounding. Where it does not cancel - a range of nought -
               the distance is wanted in pixels. */
            int units = e->zp0->ux && e->zp1->ux && e->zp2->ux;

            NEED(e->gs.loop);
            if (BADPT(e->zp0, r1) || BADPT(e->zp1, r2)) { DROP_LOOP(); break; }
            orange = units ? dproj(e, e->zp1->ux[r2] - e->zp0->ux[r1],
                                   e->zp1->uy[r2] - e->zp0->uy[r1])
                           : org_dist(e, e->zp1, r2, e->zp0, r1);
            crange = cur_dist(e, e->zp1, r2, e->zp0, r1);
            NEED(e->gs.loop);
            while (e->gs.loop > 0) {
                int32_t p = POP(), od, cd, nd;

                if (BADPT(e->zp2, p)) { e->gs.loop--; continue; }
                od = units ? dproj(e, e->zp2->ux[p] - e->zp0->ux[r1],
                                   e->zp2->uy[p] - e->zp0->uy[r1])
                           : org_dist(e, e->zp2, p, e->zp0, r1);
                cd = cur_dist(e, e->zp2, p, e->zp0, r1);
                if (od && orange) nd = muldiv(od, crange, orange);
                else if (od) nd = org_dist(e, e->zp2, p, e->zp0, r1);
                else nd = 0;
                move_pt(e, e->zp2, p, nd - cd, 1);
                e->gs.loop--;
            }
            e->gs.loop = 1;
            break;
        }
        case 0x3A: case 0x3B: {                 /* MSIRP */
            int32_t d, p, c;

            NEED(2);
            d = POP(); p = POP();
            if (BADPT(e->zp1, p) || BADPT(e->zp0, e->gs.rp0)) break;
            if (e->gs.gep1 == 0) {
                e->zp1->ox[p] = e->zp0->ox[e->gs.rp0];
                e->zp1->oy[p] = e->zp0->oy[e->gs.rp0];
                e->zp1->cx[p] = e->zp1->ox[p];
                e->zp1->cy[p] = e->zp1->oy[p];
            }
            c = cur_dist(e, e->zp1, p, e->zp0, e->gs.rp0);
            move_pt(e, e->zp1, p, d - c, 1);
            e->gs.rp1 = e->gs.rp0;
            e->gs.rp2 = p;
            if (op & 1) e->gs.rp0 = p;
            break;
        }
        case 0x3C: {                            /* ALIGNRP */
            NEED(e->gs.loop);
            if (BADPT(e->zp0, e->gs.rp0)) { DROP_LOOP(); break; }
            while (e->gs.loop > 0) {
                int32_t p = POP();

                if (!BADPT(e->zp1, p))
                    move_pt(e, e->zp1, p,
                        -cur_dist(e, e->zp1, p, e->zp0, e->gs.rp0), 1);
                e->gs.loop--;
            }
            e->gs.loop = 1;
            break;
        }
        case 0x3D: e->gs.round = R_DOUBLE; break;
        case 0x3E: case 0x3F: {                 /* MIAP */
            int32_t k, p, d, c;

            NEED(2);
            k = POP(); p = POP();
            if (BADPT(e->zp0, p) || k < 0 || k >= e->ncvt) break;
            d = e->cvt[k];
            if (e->gs.gep0 == 0) {
                e->zp0->ox[p] = mul14(d, e->gs.fvx);
                e->zp0->oy[p] = mul14(d, e->gs.fvy);
                e->zp0->cx[p] = e->zp0->ox[p];
                e->zp0->cy[p] = e->zp0->oy[p];
            }
            c = proj(e, e->zp0->cx[p], e->zp0->cy[p]);
            if (op & 1) {
                int32_t diff = d - c;

                if ((diff < 0 ? -diff : diff) > e->gs.cvt_cutin) d = c;
                d = rnd(e, d);
            }
            move_pt(e, e->zp0, p, d - c, 1);
            e->gs.rp0 = e->gs.rp1 = p;
            break;
        }
        case 0x40: case 0x41: {                 /* NPUSHB, NPUSHW */
            int k, cnt = e->code[e->ip + 1];

            for (k = 0; k < cnt; k++) {
                if (op == 0x40) PUSH(e->code[e->ip + 2 + k]);
                else PUSH(rds16(e->code + e->ip + 2 + 2 * k));
            }
            break;
        }
        case 0x42: {                            /* WS */
            int32_t v, k;

            NEED(2);
            v = POP(); k = POP();
            if (k < 0 || k >= e->nstore) break;
            e->store[k] = v;
            break;
        }
        case 0x43: {                            /* RS */
            int32_t k;

            NEED(1);
            k = POP();
            PUSH(k < 0 || k >= e->nstore ? 0 : e->store[k]);
            break;
        }
        case 0x44: case 0x70: {                 /* WCVTP, WCVTF */
            int32_t v, k;

            NEED(2);
            v = POP(); k = POP();
            if (k < 0 || k >= e->ncvt) break;
            e->cvt[k] = op == 0x70 ? mulfix(v, e->in->scale) : v;
            break;
        }
        case 0x45: {                            /* RCVT */
            int32_t k;

            NEED(1);
            k = POP();
            PUSH(k < 0 || k >= e->ncvt ? 0 : e->cvt[k]);
            break;
        }
        case 0x46: case 0x47: {                 /* GC: 46 now, 47 before */
            int32_t p;

            NEED(1);
            p = POP();
            if (BADPT(e->zp2, p)) PUSH(0);
            else if (op & 1) PUSH(dproj(e, e->zp2->ox[p], e->zp2->oy[p]));
            else PUSH(proj(e, e->zp2->cx[p], e->zp2->cy[p]));
            break;
        }
        case 0x48: {                            /* SCFS */
            int32_t v, p;

            NEED(2);
            v = POP(); p = POP();
            if (BADPT(e->zp2, p)) break;
            move_pt(e, e->zp2, p,
                    v - proj(e, e->zp2->cx[p], e->zp2->cy[p]), 1);
            if (e->gs.gep2 == 0) {
                e->zp2->ox[p] = e->zp2->cx[p];
                e->zp2->oy[p] = e->zp2->cy[p];
            }
            break;
        }
        case 0x49: case 0x4A: {                 /* MD: 49 now, 4A before */
            int32_t p2, p1;

            NEED(2);
            p2 = POP(); p1 = POP();
            if (BADPT(e->zp0, p1) || BADPT(e->zp1, p2)) PUSH(0);
            else if (op & 1) PUSH(cur_dist(e, e->zp0, p1, e->zp1, p2));
            else PUSH(org_dist(e, e->zp0, p1, e->zp1, p2));
            break;
        }
        case 0x4B: case 0x4C: PUSH(e->ppem); break;     /* MPPEM, MPS */
        case 0x4D: e->gs.auto_flip = 1; break;
        case 0x4E: e->gs.auto_flip = 0; break;
        case 0x4F: NEED(1); e->sp--; break;             /* DEBUG */
        case 0x50: case 0x51: case 0x52: case 0x53: case 0x54: case 0x55:
        case 0x5A: case 0x5B: {
            int32_t b, a, r = 0;

            NEED(2);
            b = POP(); a = POP();
            switch (op) {
            case 0x50: r = a < b;  break;
            case 0x51: r = a <= b; break;
            case 0x52: r = a > b;  break;
            case 0x53: r = a >= b; break;
            case 0x54: r = a == b; break;
            case 0x55: r = a != b; break;
            case 0x5A: r = a && b; break;
            case 0x5B: r = a || b; break;
            }
            PUSH(r);
            break;
        }
        case 0x56: case 0x57: {                 /* ODD, EVEN */
            int32_t v;

            NEED(1);
            v = rnd(e, POP()) & 127;
            PUSH(op == 0x56 ? v == 64 : v == 0);
            break;
        }
        case 0x58: {                            /* IF */
            int32_t c;

            NEED(1);
            c = POP();
            if (!c) {
                e->ip = next;
                if (skip_cond(e, 1) != 0) FAIL("IF without EIF");
                continue;
            }
            break;
        }
        case 0x59: break;                       /* EIF */
        case 0x5C: { int32_t v; NEED(1); v = POP(); PUSH(!v); break; }
        case 0x5D: case 0x71: case 0x72:        /* DELTAP1..3 */
        case 0x73: case 0x74: case 0x75: {     /* DELTAC1..3 */
            int32_t cnt, k;
            int base = op == 0x5D || op == 0x73 ? 0 :
                       op == 0x71 || op == 0x74 ? 16 : 32;

            NEED(1);
            cnt = POP();
            if (cnt < 0) FAIL("DELTA count");
            for (k = 0; k < cnt; k++) {
                int32_t a, b, c;

                NEED(2);
                a = POP(); b = POP();
                c = ((b & 0xF0) >> 4) + e->gs.delta_base + base;
                if (c != e->ppem) continue;
                b = (b & 0x0F) - 8;
                if (b >= 0) b++;
                b = b * 64 / (1 << (e->gs.delta_shift & 31));
                if (op <= 0x72) {
                    /* A point out of range is passed over rather than
                       failed, as a font tested on one size may have a
                       delta that names nothing at another. */
                    if (!BADPT(e->zp0, a)) move_pt(e, e->zp0, a, b, 1);
                } else if (a >= 0 && a < e->ncvt) {
                    e->cvt[a] += b;
                }
            }
            break;
        }
        case 0x5E: NEED(1); e->gs.delta_base = POP(); break;
        case 0x5F: NEED(1); e->gs.delta_shift = POP(); break;
        case 0x60: case 0x61: case 0x62: case 0x63:
        case 0x8B: case 0x8C: {                 /* ADD SUB DIV MUL MAX MIN */
            int32_t b, a, r = 0;

            NEED(2);
            b = POP(); a = POP();
            switch (op) {
            case 0x60: r = (int32_t)((uint32_t)a + (uint32_t)b); break;
            case 0x61: r = (int32_t)((uint32_t)a - (uint32_t)b); break;
            case 0x62:
                if (!b) FAIL("divide by zero");
                r = muldiv_t(a, 64, b);
                break;
            case 0x63: r = muldiv(a, b, 64); break;
            case 0x8B: r = a > b ? a : b; break;
            case 0x8C: r = a < b ? a : b; break;
            }
            PUSH(r);
            break;
        }
        case 0x64: case 0x65: case 0x66: case 0x67: {   /* ABS NEG FLOOR CEILING */
            int32_t v;

            NEED(1);
            v = POP();
            if (op == 0x64) v = v < 0 ? -v : v;
            else if (op == 0x65) v = -v;
            else if (op == 0x66) v &= -64;
            else v = (v + 63) & -64;
            PUSH(v);
            break;
        }
        case 0x68: case 0x69: case 0x6A: case 0x6B: {   /* ROUND */
            int32_t v;

            NEED(1);
            v = POP();
            PUSH(rnd(e, v));
            break;
        }
        case 0x6C: case 0x6D: case 0x6E: case 0x6F:     /* NROUND */
            NEED(1);
            break;
        case 0x76: case 0x77: {                 /* SROUND, S45ROUND */
            int32_t s;

            NEED(1);
            s = POP();
            super_round(e, op == 0x76 ? 0x4000 : 0x2D41, s);
            e->gs.round = op == 0x76 ? R_SUPER : R_SUPER45;
            break;
        }
        case 0x78: case 0x79: {                 /* JROT, JROF */
            int32_t c, off;

            NEED(2);
            c = POP(); off = POP();
            if ((op == 0x78) == (c != 0)) {
                if ((int64_t)e->ip + off < 0 || (int64_t)e->ip + off > e->len)
                    FAIL("JROT/JROF");
                next = (uint32_t)((int64_t)e->ip + off);
            }
            break;
        }
        case 0x7A: e->gs.round = R_OFF; break;
        case 0x7C: e->gs.round = R_UP; break;
        case 0x7D: e->gs.round = R_DOWN; break;
        case 0x7E: case 0x7F: NEED(1); e->sp--; break;  /* SANGW, AA */
        case 0x80: {                            /* FLIPPT */
            NEED(e->gs.loop);
            while (e->gs.loop > 0) {
                int32_t p = POP();

                if (!BADPT(e->zp0, p)) e->zp0->on[p] ^= 1;
                e->gs.loop--;
            }
            e->gs.loop = 1;
            break;
        }
        case 0x81: case 0x82: {                 /* FLIPRGON, FLIPRGOFF */
            int32_t hi, lo, i;

            NEED(2);
            hi = POP(); lo = POP();
            if (BADPT(e->zp0, lo) || BADPT(e->zp0, hi)) break;
            for (i = lo; i <= hi; i++) e->zp0->on[i] = op == 0x81;
            break;
        }
        case 0x85: NEED(1); e->gs.scan_control = POP(); break;
        case 0x8D: NEED(1); e->gs.scan_type = POP(); break;
        case 0x88: {                            /* GETINFO */
            int32_t sel, r = 0;

            NEED(1);
            sel = POP();
            /* Version 35, the rasteriser of the late 1990s, in black and
               white: a font asking takes its classic bilevel paths and
               none of the ones written for ClearType. */
            if (sel & 1) r |= 35;
            PUSH(r);
            break;
        }
        case 0x8A: {                            /* ROLL */
            int32_t a, b, c;

            NEED(3);
            c = e->st[e->sp - 1];
            b = e->st[e->sp - 2];
            a = e->st[e->sp - 3];
            e->st[e->sp - 1] = a;
            e->st[e->sp - 2] = c;
            e->st[e->sp - 3] = b;
            break;
        }
        case 0x8E: {                            /* INSTCTRL */
            int32_t sel, v, bit;

            NEED(2);
            sel = POP(); v = POP();
            if (sel < 1 || sel > 3) FAIL("INSTCTRL");
            if (!e->in_prep) break;
            bit = 1 << (sel - 1);
            e->gs.instruct_control = (e->gs.instruct_control & ~bit) |
                                     (v ? bit : 0);
            break;
        }
        default:
            if (op >= 0xB0 && op <= 0xBF) {     /* PUSHB, PUSHW */
                int k, cnt = op <= 0xB7 ? op - 0xAF : op - 0xB7;

                for (k = 0; k < cnt; k++) {
                    if (op <= 0xB7) PUSH(e->code[e->ip + 1 + k]);
                    else PUSH(rds16(e->code + e->ip + 1 + 2 * k));
                }
                break;
            }
            if (op >= 0xC0) {                   /* MDRP, MIRP */
                int32_t p, k = 0, od, d, cd;
                int rp0 = e->gs.rp0, mirp = op >= 0xE0;

                if (mirp) { NEED(2); k = POP(); } else NEED(1);
                p = POP();
                if (BADPT(e->zp1, p) || BADPT(e->zp0, rp0) ||
                    (mirp && k + 1 != 0 && (k < 0 || k >= e->ncvt))) {
                    e->gs.rp1 = rp0;
                    e->gs.rp2 = p;
                    if (op & 16) e->gs.rp0 = p;
                    break;
                }

                if (mirp) {
                    int32_t cv;

                    cv = k + 1 == 0 ? 0 : e->cvt[k];

                    if ((cv - e->gs.sw_value < 0 ? e->gs.sw_value - cv
                                                 : cv - e->gs.sw_value) <
                        e->gs.sw_cutin)
                        cv = cv >= 0 ? e->gs.sw_value : -e->gs.sw_value;

                    /* A point in the twilight zone has no original
                       position until this gives it one, along the
                       freedom vector from the reference point. */
                    if (e->gs.gep1 == 0) {
                        e->zp1->ox[p] = e->zp0->ox[rp0] + mul14(cv, e->gs.fvx);
                        e->zp1->oy[p] = e->zp0->oy[rp0] + mul14(cv, e->gs.fvy);
                        e->zp1->cx[p] = e->zp1->ox[p];
                        e->zp1->cy[p] = e->zp1->oy[p];
                    }
                    od = org_dist(e, e->zp1, p, e->zp0, rp0);
                    cd = cur_dist(e, e->zp1, p, e->zp0, rp0);
                    if (e->gs.auto_flip && ((od ^ cv) < 0)) cv = -cv;
                    if (op & 4) {
                        if (e->gs.gep0 == e->gs.gep1) {
                            int32_t df = cv - od;

                            if ((df < 0 ? -df : df) > e->gs.cvt_cutin) cv = od;
                        }
                        d = rnd(e, cv);
                    } else {
                        d = cv;
                    }
                } else {
                    od = org_dist(e, e->zp1, p, e->zp0, rp0);
                    if ((od - e->gs.sw_value < 0 ? e->gs.sw_value - od
                                                 : od - e->gs.sw_value) <
                        e->gs.sw_cutin)
                        od = od >= 0 ? e->gs.sw_value : -e->gs.sw_value;
                    d = (op & 4) ? rnd(e, od) : od;
                    cd = cur_dist(e, e->zp1, p, e->zp0, rp0);
                }

                if (op & 8) {                   /* keep the minimum */
                    if (od >= 0) { if (d < e->gs.min_dist) d = e->gs.min_dist; }
                    else if (d > -e->gs.min_dist) d = -e->gs.min_dist;
                }
                move_pt(e, e->zp1, p, d - cd, 1);
                e->gs.rp1 = rp0;
                e->gs.rp2 = p;
                if (op & 16) e->gs.rp0 = p;
                break;
            }
            if (e->in->idefs && e->in->idefs[op].ok) {
                struct def *d = &e->in->idefs[op];

                if (e->ncall >= MAXCALL) FAIL("calls nested too deep");
                e->fr[e->ncall].code = e->code;
                e->fr[e->ncall].len = e->len;
                e->fr[e->ncall].ret = next;
                e->fr[e->ncall].start = d->start;
                e->fr[e->ncall].count = 1;
                e->ncall++;
                e->code = d->code;
                e->len = d->len;
                e->ip = d->start;
                continue;
            }
            FAIL("an instruction this does not know");
        }
        e->ip = next;
    }
}

/* ------------------------------------------------------------------ */
/* A size                                                              */
/* ------------------------------------------------------------------ */

static struct exec g_e;

static void inst_free(struct inst *in)
{
    if (in->cvt) kfree(in->cvt);
    if (in->store) kfree(in->store);
    if (in->fdefs) kfree(in->fdefs);
    if (in->idefs) kfree(in->idefs);
    if (in->stack) kfree(in->stack);
    if (in->tw) kfree(in->tw);
    in->cvt = in->cvt0 = in->store = in->store0 = in->stack = NULL;
    in->tw = in->tw0 = NULL;
    in->twon = in->twtf = NULL;
    in->fdefs = in->idefs = NULL;
    in->f = NULL;
    in->state = 0;
}

void ttf_hint_forget(const struct ttf *f)
{
    int i;

    for (i = 0; i < NINST; i++)
        if (g_inst[i].f == f) inst_free(&g_inst[i]);
}

static void twilight_zone(struct exec *e, struct inst *in)
{
    struct zone *z = &e->z[0];

    z->n = z->nreal = in->ntw;
    z->ox = in->tw;
    z->oy = in->tw + in->ntw;
    z->cx = in->tw + 2 * in->ntw;
    z->cy = in->tw + 3 * in->ntw;
    z->ux = z->uy = NULL;
    z->on = in->twon;
    z->tf = in->twtf;
    z->end = NULL;
    z->ncont = 0;
}

static void exec_begin(struct exec *e, struct inst *in, const struct gstate *gs)
{
    e->in = in;
    e->gs = *gs;
    e->st = in->stack;
    e->smax = in->nstack;
    e->sp = 0;
    e->cvt = in->cvt;
    e->ncvt = in->ncvt;
    e->store = in->store;
    e->nstore = in->nstore;
    e->ppem = in->ppem;
    e->in_prep = 0;
    twilight_zone(e, in);
    set_zps(e);
    update_fdotp(e);
}

/* The font's maxp, version 1.0: how much each program may ask for. */
static int maxp_field(const struct ttf *f, int at)
{
    uint32_t off, len;

    if (ttf_table(f, "maxp", &off, &len) != 0 || len < 32) return -1;
    return rd16(f->data + off + at);
}

static struct inst *inst_get(const struct ttf *f, int ppem)
{
    struct inst *in = NULL;
    uint32_t fpgm = 0, fpgm_len = 0, prep = 0, prep_len = 0, cvt = 0, cvt_len = 0;
    int i, mstack, mstore, mfdefs, midefs, mtw;
    struct exec *e = &g_e;
    struct zone *gz = &e->z[1];

    for (i = 0; i < NINST; i++)
        if (g_inst[i].f == f && g_inst[i].ppem == ppem) {
            g_inst[i].last = ++g_clock;
            return &g_inst[i];
        }

    for (i = 0; i < NINST; i++)
        if (!in || g_inst[i].last < in->last) in = &g_inst[i];
    inst_free(in);
    in->f = f;
    in->ppem = ppem;
    in->last = ++g_clock;
    in->state = -1;

    mstack = maxp_field(f, 24);
    mstore = maxp_field(f, 18);
    mfdefs = maxp_field(f, 20);
    midefs = maxp_field(f, 22);
    mtw    = maxp_field(f, 16);
    if (mstack < 0) return in;                  /* maxp 0.5: no hinting */

    ttf_table(f, "fpgm", &fpgm, &fpgm_len);
    ttf_table(f, "prep", &prep, &prep_len);
    ttf_table(f, "cvt ", &cvt, &cvt_len);

    in->scale = muldiv(ppem * 64, 0x10000, f->units_per_em);
    in->ncvt = (int)(cvt_len / 2);
    in->nstore = mstore;
    in->nfdefs = mfdefs;
    in->nstack = mstack + 32;
    in->ntw = mtw;

    in->cvt = (int32_t *)kalloc((size_t)(2 * in->ncvt + 1) * 4);
    in->store = (int32_t *)kalloc((size_t)(2 * in->nstore + 1) * 4);
    in->fdefs = (struct def *)kalloc((size_t)(in->nfdefs + 1) * sizeof(struct def));
    in->stack = (int32_t *)kalloc((size_t)in->nstack * 4);
    in->tw = (int32_t *)kalloc((size_t)(8 * in->ntw + 1) * 4 + (size_t)(2 * in->ntw + 1));
    if (midefs > 0)
        in->idefs = (struct def *)kalloc(256 * sizeof(struct def));
    if (!in->cvt || !in->store || !in->fdefs || !in->stack || !in->tw ||
        (midefs > 0 && !in->idefs)) {
        inst_free(in);
        in->f = f;
        in->ppem = ppem;
        in->state = -1;
        return in;
    }
    in->cvt0 = in->cvt + in->ncvt;
    in->store0 = in->store + in->nstore;
    in->tw0 = in->tw + 4 * in->ntw;
    in->twon = (uint8_t *)(in->tw + 8 * in->ntw);
    in->twtf = in->twon + in->ntw;

    for (i = 0; i < in->ncvt; i++)
        in->cvt[i] = mulfix(rds16(f->data + cvt + 2 * i), in->scale);
    for (i = 0; i < in->nstore; i++) in->store[i] = 0;
    for (i = 0; i < in->nfdefs; i++) in->fdefs[i].ok = 0;
    if (in->idefs) for (i = 0; i < 256; i++) in->idefs[i].ok = 0;
    for (i = 0; i < 8 * in->ntw; i++) in->tw[i] = 0;
    for (i = 0; i < 2 * in->ntw; i++) in->twon[i] = 0;

    gs_default(&in->gs);
    gz->n = gz->nreal = 0;
    gz->ncont = 0;
    gz->ux = gz->uy = NULL;

    if (fpgm_len) {
        exec_begin(e, in, &in->gs);
        if (run(e, f->data + fpgm, fpgm_len) != 0) {
            complain(e, e->why);
            return in;
        }
    }
    if (prep_len) {
        exec_begin(e, in, &in->gs);
        e->in_prep = 1;
        if (run(e, f->data + prep, prep_len) != 0) {
            complain(e, e->why);
            return in;
        }
        /*
         * What prep left is every glyph's starting state - unless it
         * asked, through INSTCTRL, for the defaults to stand. The
         * reference points, zones, loop and the three vectors are the
         * defaults either way: Liberation's prep ends on SVTCA[0], and a
         * glyph program that begins with DELTAP on its advance point
         * means the x axis, which is where every glyph starts.
         */
        if (e->gs.instruct_control & 2) {
            int ic = e->gs.instruct_control;

            gs_default(&in->gs);
            in->gs.instruct_control = ic;
        } else {
            in->gs = e->gs;
        }
    }
    in->gs.rp0 = in->gs.rp1 = in->gs.rp2 = 0;
    in->gs.gep0 = in->gs.gep1 = in->gs.gep2 = 1;
    in->gs.loop = 1;
    in->gs.pvx = in->gs.fvx = in->gs.dvx = 0x4000;
    in->gs.pvy = in->gs.fvy = in->gs.dvy = 0;

    for (i = 0; i < in->ncvt; i++) in->cvt0[i] = in->cvt[i];
    for (i = 0; i < in->nstore; i++) in->store0[i] = in->store[i];
    for (i = 0; i < 4 * in->ntw; i++) in->tw0[i] = in->tw[i];
    in->state = 1;
    return in;
}

/* ------------------------------------------------------------------ */
/* A glyph                                                             */
/* ------------------------------------------------------------------ */

#define HMAX (TTF_MAX_POINTS + 4)

static int32_t g_ox[HMAX], g_oy[HMAX], g_cx[HMAX], g_cy[HMAX];
static int32_t g_ux[HMAX], g_uy[HMAX];
static uint8_t g_on[HMAX], g_tf[HMAX];
static uint16_t g_end[TTF_MAX_CONTOURS];
static uint16_t g_rel[TTF_MAX_CONTOURS];
static int g_ncont;
static struct ttf_outline g_tmp;

/* A glyph's program over points base .. base + n - 1 and the four
   phantoms after them, whose contours begin at contour c0. */
static int hint_points(struct inst *in, const uint8_t *code, uint32_t len,
                       int base, int n, int c0, int with_units)
{
    struct exec *e = &g_e;
    struct zone *z = &e->z[1];
    int i;

    if (!len || (in->gs.instruct_control & 1)) return 0;

    for (i = 0; i < in->ncvt; i++) in->cvt[i] = in->cvt0[i];
    for (i = 0; i < in->nstore; i++) in->store[i] = in->store0[i];
    for (i = 0; i < 4 * in->ntw; i++) in->tw[i] = in->tw0[i];
    for (i = 0; i < in->ntw; i++) in->twtf[i] = 0;

    exec_begin(e, in, &in->gs);
    z->n = n + 4;
    z->nreal = n;
    z->ox = g_ox + base; z->oy = g_oy + base;
    z->cx = g_cx + base; z->cy = g_cy + base;
    z->ux = with_units ? g_ux + base : NULL;
    z->uy = with_units ? g_uy + base : NULL;
    z->on = g_on + base;
    z->tf = g_tf + base;
    for (i = c0; i < g_ncont; i++) g_rel[i - c0] = (uint16_t)(g_end[i] - base);
    z->end = g_rel;
    z->ncont = g_ncont - c0;
    for (i = 0; i < n + 4; i++) z->tf[i] = 0;

    if (run(e, code, len) != 0) {
        complain(e, e->why);
        return -1;
    }
    return 0;
}

static void lsb_adv(const struct ttf *f, uint16_t g, int32_t *lsb, int32_t *adv)
{
    uint32_t off, len, at;

    *lsb = 0;
    *adv = ttf_advance(f, g);
    if (ttf_table(f, "hmtx", &off, &len) != 0) return;
    if (g < f->num_hmetrics) at = (uint32_t)g * 4 + 2;
    else at = (uint32_t)f->num_hmetrics * 4 + (uint32_t)(g - f->num_hmetrics) * 2;
    if (at + 2 <= len) *lsb = rds16(f->data + off + at);
}

/* The four phantom points of a glyph whose box begins at xmin, scaled,
   and put on the grid where they ARE rather than where they were: a
   program that shifts a point with the advance point - a block element
   does - then moves it by the rounding, as the font expects. */
static void phantoms(struct inst *in, uint16_t g, int32_t xmin, int at)
{
    const struct ttf *f = in->f;
    int32_t lsb, adv, ux[4], uy[4];
    int i;

    lsb_adv(f, g, &lsb, &adv);
    ux[0] = xmin - lsb;  uy[0] = 0;
    ux[1] = ux[0] + adv; uy[1] = 0;
    ux[2] = 0;           uy[2] = f->ascender;
    ux[3] = 0;           uy[3] = f->descender;
    for (i = 0; i < 4; i++) {
        g_ux[at + i] = ux[i];
        g_uy[at + i] = uy[i];
        g_ox[at + i] = g_cx[at + i] = mulfix(ux[i], in->scale);
        g_oy[at + i] = g_cy[at + i] = mulfix(uy[i], in->scale);
        if (i < 2) g_cx[at + i] = pix_round(g_cx[at + i]);
        else g_cy[at + i] = pix_round(g_cy[at + i]);
        g_on[at + i] = 1;
        g_tf[at + i] = 0;
    }
}

#define COMP_WORDS      0x0001
#define COMP_XY         0x0002
#define COMP_ROUND      0x0004
#define COMP_SCALE      0x0008
#define COMP_MORE       0x0020
#define COMP_XYSCALE    0x0040
#define COMP_2X2        0x0080
#define COMP_INSTR      0x0100
#define COMP_METRICS    0x0200

/*
 * The glyph loaded and hinted into points base onwards, its phantoms
 * left in pp. A composite hints each part with the part's own program,
 * places it - on the grid, where the flags ask - and then runs its own
 * program over the whole, which is how an accent is kept clear of the
 * letter under it at every size. Returns how many points, or -1.
 */
static int load(struct inst *in, uint16_t g, int base, int depth,
                int32_t pp[8])
{
    const struct ttf *f = in->f;
    uint32_t off, len, at;
    int ncont, n, i;

    if (depth > 6) return -1;
    if (ttf_glyph_span(f, g, &off, &len) != 0) return -1;
    if (base + 4 > HMAX) return -1;

    if (len == 0) {                             /* a space */
        phantoms(in, g, 0, base);
        for (i = 0; i < 4; i++) { pp[2 * i] = g_cx[base + i]; pp[2 * i + 1] = g_cy[base + i]; }
        return 0;
    }
    if (len < 10) return -1;
    ncont = rds16(f->data + off);

    if (ncont >= 0) {
        int c0 = g_ncont;
        uint32_t ilen;

        g_tmp.npoints = 0;
        g_tmp.ncontours = 0;
        if (ncont == 0) {                       /* no outline at all */
            phantoms(in, g, 0, base);
            for (i = 0; i < 4; i++) { pp[2 * i] = g_cx[base + i]; pp[2 * i + 1] = g_cy[base + i]; }
            return 0;
        }
        if (ttf_simple_outline(f, off, len, ncont, &g_tmp, 0, 0, 0) != 0)
            return -1;
        n = g_tmp.npoints;
        if (base + n + 4 > HMAX || g_ncont + ncont > TTF_MAX_CONTOURS)
            return -1;
        for (i = 0; i < n; i++) {
            g_ux[base + i] = g_tmp.x[i];
            g_uy[base + i] = g_tmp.y[i];
            g_ox[base + i] = g_cx[base + i] = mulfix(g_tmp.x[i], in->scale);
            g_oy[base + i] = g_cy[base + i] = mulfix(g_tmp.y[i], in->scale);
            g_on[base + i] = g_tmp.on[i];
        }
        for (i = 0; i < ncont; i++)
            g_end[g_ncont++] = (uint16_t)(base + g_tmp.end[i]);
        phantoms(in, g, rds16(f->data + off + 2), base + n);

        at = 10 + (uint32_t)ncont * 2;
        if (at + 2 > len) return -1;
        ilen = rd16(f->data + off + at);
        if (at + 2 + ilen > len) return -1;
        if (hint_points(in, f->data + off + at + 2, ilen, base, n, c0, 1) != 0)
            return -1;
        for (i = 0; i < 4; i++) {
            pp[2 * i] = g_cx[base + n + i];
            pp[2 * i + 1] = g_cy[base + n + i];
        }
        return n;
    }

    /* A composite. */
    {
        int c0 = g_ncont, total = 0, have_metrics = 0;
        int32_t mypp[8], cpp[8];
        uint16_t flags = 0;

        at = 10;
        for (;;) {
            uint16_t index;
            int32_t a1, a2, dx, dy, udx, udy;
            int32_t xx = 0x4000, yx = 0, xy = 0, yy = 0x4000;
            int m, cb = base + total;

            if (at + 4 > len) return -1;
            flags = rd16(f->data + off + at);
            index = rd16(f->data + off + at + 2);
            at += 4;
            if (flags & COMP_WORDS) {
                if (at + 4 > len) return -1;
                a1 = (flags & COMP_XY) ? rds16(f->data + off + at)
                                       : rd16(f->data + off + at);
                a2 = (flags & COMP_XY) ? rds16(f->data + off + at + 2)
                                       : rd16(f->data + off + at + 2);
                at += 4;
            } else {
                if (at + 2 > len) return -1;
                a1 = (flags & COMP_XY) ? (int8_t)f->data[off + at]
                                       : f->data[off + at];
                a2 = (flags & COMP_XY) ? (int8_t)f->data[off + at + 1]
                                       : f->data[off + at + 1];
                at += 2;
            }
            if (flags & COMP_SCALE) {
                if (at + 2 > len) return -1;
                xx = yy = rds16(f->data + off + at);
                at += 2;
            } else if (flags & COMP_XYSCALE) {
                if (at + 4 > len) return -1;
                xx = rds16(f->data + off + at);
                yy = rds16(f->data + off + at + 2);
                at += 4;
            } else if (flags & COMP_2X2) {
                if (at + 8 > len) return -1;
                xx = rds16(f->data + off + at);
                yx = rds16(f->data + off + at + 2);
                xy = rds16(f->data + off + at + 4);
                yy = rds16(f->data + off + at + 6);
                at += 8;
            }

            m = load(in, index, cb, depth + 1, cpp);
            if (m < 0) return -1;

            if (xx != 0x4000 || yx || xy || yy != 0x4000)
                for (i = cb; i < cb + m; i++) {
                    int32_t x = g_cx[i], y = g_cy[i];

                    g_cx[i] = mul14(x, xx) + mul14(y, xy);
                    g_cy[i] = mul14(x, yx) + mul14(y, yy);
                    x = g_ux[i]; y = g_uy[i];
                    g_ux[i] = mul14(x, xx) + mul14(y, xy);
                    g_uy[i] = mul14(x, yx) + mul14(y, yy);
                }

            if (flags & COMP_XY) {
                udx = a1;
                udy = a2;
                dx = mulfix(a1, in->scale);
                dy = mulfix(a2, in->scale);
                if (flags & COMP_ROUND) { dx = pix_round(dx); dy = pix_round(dy); }
            } else {
                /* Point matching: the part's point a2 put on the whole's
                   point a1, both as they are after hinting. */
                if (a1 >= total || a2 >= m) return -1;
                dx = g_cx[base + a1] - g_cx[cb + a2];
                dy = g_cy[base + a1] - g_cy[cb + a2];
                udx = g_ux[base + a1] - g_ux[cb + a2];
                udy = g_uy[base + a1] - g_uy[cb + a2];
            }
            for (i = cb; i < cb + m; i++) {
                g_cx[i] += dx; g_cy[i] += dy;
                g_ox[i] = g_cx[i]; g_oy[i] = g_cy[i];
                g_ux[i] += udx; g_uy[i] += udy;
            }
            if (flags & COMP_METRICS) {
                for (i = 0; i < 8; i++) mypp[i] = cpp[i];
                have_metrics = 1;
            }
            total += m;
            if (!(flags & COMP_MORE)) break;
        }

        if (base + total + 4 > HMAX) return -1;
        phantoms(in, g, rds16(f->data + off + 2), base + total);
        if (have_metrics)
            for (i = 0; i < 4; i++) {
                g_ox[base + total + i] = g_cx[base + total + i] = mypp[2 * i];
                g_oy[base + total + i] = g_cy[base + total + i] = mypp[2 * i + 1];
            }

        if (flags & COMP_INSTR) {
            uint32_t ilen;

            if (at + 2 > len) return -1;
            ilen = rd16(f->data + off + at);
            if (at + 2 + ilen > len) return -1;
            /* The whole's program sees the parts where their own
               programs left them, as its original outline. */
            for (i = base; i < base + total + 4; i++) {
                g_ox[i] = g_cx[i];
                g_oy[i] = g_cy[i];
            }
            if (hint_points(in, f->data + off + at + 2, ilen, base, total,
                            c0, 0) != 0)
                return -1;
        }
        for (i = 0; i < 4; i++) {
            pp[2 * i] = g_cx[base + total + i];
            pp[2 * i + 1] = g_cy[base + total + i];
        }
        return total;
    }
}

int ttf_hinted(const struct ttf *f, uint16_t glyph, int ppem,
               struct ttf_outline *out)
{
    struct inst *in;
    int32_t pp[8];
    int n, i;

    if (f->t1 || ppem <= 0 || ppem > 2000) return -1;
    in = inst_get(f, ppem);
    if (!in || in->state != 1) return -1;

    g_ncont = 0;
    n = load(in, glyph, 0, 0, pp);
    if (n < 0) return -1;

    /* The pen is wherever the program left the first phantom point. */
    for (i = 0; i < n; i++) {
        out->x[i] = g_cx[i] - pp[0];
        out->y[i] = g_cy[i];
        out->on[i] = g_on[i] & 1;
    }
    for (i = 0; i < g_ncont; i++) out->end[i] = g_end[i];
    out->npoints = n;
    out->ncontours = g_ncont;
    return 0;
}
