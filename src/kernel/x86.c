/*
 * x86.c - an 8086 interpreter, for real-mode DOS code.
 *
 * Milestone 18.4, and the one place decision 2 does not reach. "DOS
 * programs" settled it in September 2026: real mode does not exist in
 * long mode to be used natively, so a real-mode program's instructions are
 * decoded here, DOSBox-shaped, while Win16 code and a DOS extender's 32-bit
 * code still run on the processor itself. Nothing here interprets those.
 *
 * **A 386 IN REAL MODE**, which is what a program of 1990 to 1993 found
 * when it asked. The 8086 set; the 186's PUSH immediate, IMUL immediate,
 * shift by immediate, PUSHA, ENTER and BOUND; and the 386's operand and
 * address size prefixes with the 0Fh instructions that come with them.
 * The flags answer the CPU tests the era's startup code ran: bits 12 to
 * 14 of FLAGS hold what is written, which a 286 in real mode does not, and
 * AC and ID do not, which a 486 does.
 *
 * **WHAT IS NOT HERE IS NOT GUESSED AT.** An instruction this does not
 * know raises INT 6, as a 286 and later did, and the machine's handler
 * for it names the bytes - so a program that probes for an instruction by
 * catching the fault still can, and one that needs something missing says
 * what. Entering protected mode is refused the same way: LMSW and MOV CR0
 * with PE set, because a program that wants protected mode wants an
 * extender, and 18.3 is that - or, since 18.11, a DPMI host, which is
 * how a real-mode program's own extender gets there: dosdpmi.c switches
 * this interpreter into protected mode, and x86_set_seg says what that
 * changes.
 *
 * Coprocessor instructions are decoded and do nothing, which is what an
 * ESC was on a machine with no 8087: FNSTSW leaves its operand alone, and
 * that is how every program of the era found out it had no coprocessor.
 *
 * It has no VFS, no DOS and no screen in it, which is what lets
 * tools/x86check.c compile it on the host and compare every arithmetic
 * instruction with the processor's own answer.
 */

#include "x86.h"

#define CF X86_CF
#define PF X86_PF
#define AF X86_AF
#define ZF X86_ZF
#define SF X86_SF
#define TF X86_TF
#define IFL X86_IF
#define DF X86_DF
#define OF X86_OF

#define ARITH (CF | PF | AF | ZF | SF | OF)

static const uint32_t MASK[5] = { 0, 0xFFu, 0xFFFFu, 0, 0xFFFFFFFFu };
static const uint32_t SIGN[5] = { 0, 0x80u, 0x8000u, 0, 0x80000000u };

struct pk16 { uint16_t v; } __attribute__((packed));
struct pk32 { uint32_t v; } __attribute__((packed));

/* Whether a byte has an even number of bits set, which is what PF says. */
static int parity(uint32_t v)
{
    v &= 0xFF;
    v ^= v >> 4;
    v ^= v >> 2;
    v ^= v >> 1;
    return !(v & 1);
}

/* ------------------------------------------------------------------ */
/* Memory                                                             */
/* ------------------------------------------------------------------ */

/* The BIOS lives at F0000, and a ROM ignores a write. */
static int rom(uint32_t lin) { return lin - 0xF0000u < 0x10000u; }

uint8_t x86_rd8(struct x86 *c, uint32_t lin)
{
    lin &= c->amask;
    if (lin - c->vlo < c->vlen) return c->vread(c->ctx, lin);
    if (lin >= c->memsz) return 0xFF;           /* nothing there: a floating bus */
    return c->mem[lin];
}

void x86_wr8(struct x86 *c, uint32_t lin, uint8_t v)
{
    lin &= c->amask;
    if (lin - c->vlo < c->vlen) { c->vwrite(c->ctx, lin, v); return; }
    if (rom(lin) || lin >= c->memsz) return;
    c->mem[lin] = v;
}

/* Whether a run of n bytes at lin is ordinary memory with no wrap in it. */
static int plain(struct x86 *c, uint32_t lin, uint32_t n)
{
    if (lin + n - 1 > c->amask || lin + n - 1 < lin) return 0;
    if (lin + n > c->memsz) return 0;
    if (lin + n > c->vlo && lin < c->vlo + c->vlen) return 0;
    return 1;
}

uint16_t x86_rd16(struct x86 *c, uint32_t lin)
{
    lin &= c->amask;
    if (plain(c, lin, 2)) return ((const struct pk16 *)(c->mem + lin))->v;
    return (uint16_t)(x86_rd8(c, lin) | x86_rd8(c, lin + 1) << 8);
}

static uint32_t rd32(struct x86 *c, uint32_t lin)
{
    lin &= c->amask;
    if (plain(c, lin, 4)) return ((const struct pk32 *)(c->mem + lin))->v;
    return (uint32_t)x86_rd16(c, lin) | (uint32_t)x86_rd16(c, lin + 2) << 16;
}

void x86_wr16(struct x86 *c, uint32_t lin, uint16_t v)
{
    lin &= c->amask;
    if (plain(c, lin, 2) && !rom(lin) && !rom(lin + 1)) {
        ((struct pk16 *)(c->mem + lin))->v = v;
        return;
    }
    x86_wr8(c, lin, (uint8_t)v);
    x86_wr8(c, lin + 1, (uint8_t)(v >> 8));
}

static void wr32(struct x86 *c, uint32_t lin, uint32_t v)
{
    x86_wr16(c, lin, (uint16_t)v);
    x86_wr16(c, lin + 2, (uint16_t)(v >> 16));
}

static uint32_t rdn(struct x86 *c, uint32_t lin, int sz)
{
    return sz == 1 ? x86_rd8(c, lin) : sz == 2 ? x86_rd16(c, lin) : rd32(c, lin);
}

static void wrn(struct x86 *c, uint32_t lin, uint32_t v, int sz)
{
    if (sz == 1) x86_wr8(c, lin, (uint8_t)v);
    else if (sz == 2) x86_wr16(c, lin, (uint16_t)v);
    else wr32(c, lin, v);
}

/*
 * **PROTECTED MODE IS A SEGMENT LOAD, AND LITTLE ELSE.** A DPMI client's
 * code is the same instructions with three differences: a selector names
 * a descriptor rather than a paragraph, which desc() looks up and this
 * caches as the processor does; a 32-bit code segment makes 32 bits the
 * default operand and address size and EIP 32 bits; and a 32-bit stack
 * segment makes ESP the stack pointer. Interrupts and faults go through
 * the machine's pmint(), which is the DPMI host's. There are no rings,
 * no limits checked and no paging: the client is the only thing here.
 */
int x86_set_seg(struct x86 *c, int s, uint16_t v)
{
    uint32_t base = (uint32_t)v << 4, limit;
    int big = 0;
    uint8_t acc;

    if (c->pm) {
        if ((v & 0xFFFC) == 0) {                /* the null selector */
            if (s == X86_CS || s == X86_SS) return -1;
            base = 0;
        } else {
            int r = c->desc ? c->desc(c->ctx, v, &base, &limit, &big, &acc) : -1;
            if (r != 0) return r;
        }
    }
    c->sr[s] = v;
    c->base[s] = base;
    c->big[s] = (uint8_t)(big != 0);
    if (s == X86_CS) c->ipmask = big ? 0xFFFFFFFFu : 0xFFFFu;
    if (s == X86_SS) c->spmask = big ? 0xFFFFFFFFu : 0xFFFFu;
    return 0;
}

/*
 * **A FAULT RESTARTS THE INSTRUCTION**, so it leaves the stack as it was
 * before it: a RETF whose CS is not present has popped its return address
 * by then, and Borland's RTM loads the segment and IRETs back to the RETF,
 * which must pop the same two words again. Every instruction here that
 * can fault on a segment load either loads first or only moves the stack
 * before it, so ESP is the one register to put back.
 */
void x86_fault(struct x86 *c, int v, uint32_t err)
{
    c->ip = c->start;
    c->r[X86_SP] = c->start_sp;
    if (c->pm && c->pmint) c->pmint(c->ctx, c, v, X86_FAULT, err);
    else x86_interrupt(c, (uint8_t)v);
}

/* A segment load inside an instruction: a selector that is not there is
   the program's general protection fault, with the selector as its code,
   and one whose segment is marked not present is the segment-not-present
   fault - or the stack fault, for SS - which is how a protected-mode
   program loaded its segments on demand. Borland's RTM does. */
static int lseg(struct x86 *c, int s, uint16_t v)
{
    int r = x86_set_seg(c, s, v);
    if (r == 0) return 0;
    if (!c->pm) x86_fault(c, 6, 0);
    else if (r == 1) x86_fault(c, s == X86_SS ? 12 : 11, (uint32_t)v & 0xFFFC);
    else x86_fault(c, 13, (uint32_t)v & 0xFFFC);
    return -1;
}

/* ------------------------------------------------------------------ */
/* Registers, fetch and the stack                                     */
/* ------------------------------------------------------------------ */

static uint32_t rget(struct x86 *c, int i, int sz)
{
    if (sz == 1) return i < 4 ? c->r[i] & 0xFF : (c->r[i - 4] >> 8) & 0xFF;
    if (sz == 2) return c->r[i] & 0xFFFF;
    return c->r[i];
}

static void rset(struct x86 *c, int i, int sz, uint32_t v)
{
    if (sz == 1) {
        if (i < 4) c->r[i] = (c->r[i] & ~0xFFu) | (v & 0xFF);
        else c->r[i - 4] = (c->r[i - 4] & ~0xFF00u) | (v & 0xFF) << 8;
    } else if (sz == 2) {
        c->r[i] = (c->r[i] & 0xFFFF0000u) | (v & 0xFFFF);
    } else {
        c->r[i] = v;
    }
}

static uint8_t f8(struct x86 *c)
{
    uint8_t v = x86_rd8(c, c->base[X86_CS] + c->ip);
    c->ip = (c->ip + 1) & c->ipmask;
    return v;
}

static uint16_t f16(struct x86 *c)
{
    uint16_t lo = f8(c);
    return (uint16_t)(lo | f8(c) << 8);
}

static uint32_t f32(struct x86 *c)
{
    uint32_t lo = f16(c);
    return lo | (uint32_t)f16(c) << 16;
}

static uint32_t fimm(struct x86 *c, int sz)
{
    return sz == 1 ? f8(c) : sz == 2 ? f16(c) : f32(c);
}

/* SP, or ESP with a 32-bit stack segment. */
static void sp_set(struct x86 *c, uint32_t v)
{
    c->r[X86_SP] = (c->r[X86_SP] & ~c->spmask) | (v & c->spmask);
}

void x86_push16(struct x86 *c, uint16_t v)
{
    uint32_t sp = (c->r[X86_SP] - 2) & c->spmask;
    sp_set(c, sp);
    x86_wr16(c, c->base[X86_SS] + sp, v);
}

uint16_t x86_pop16(struct x86 *c)
{
    uint32_t sp = c->r[X86_SP] & c->spmask;
    uint16_t v = x86_rd16(c, c->base[X86_SS] + sp);
    sp_set(c, sp + 2);
    return v;
}

static void push32(struct x86 *c, uint32_t v)
{
    uint32_t sp = (c->r[X86_SP] - 4) & c->spmask;
    sp_set(c, sp);
    wr32(c, c->base[X86_SS] + sp, v);
}

static uint32_t pop32(struct x86 *c)
{
    uint32_t sp = c->r[X86_SP] & c->spmask;
    uint32_t v = rd32(c, c->base[X86_SS] + sp);
    sp_set(c, sp + 4);
    return v;
}

void x86_push32(struct x86 *c, uint32_t v) { push32(c, v); }
uint32_t x86_pop32(struct x86 *c) { return pop32(c); }

static void pushn(struct x86 *c, uint32_t v, int sz)
{
    if (sz == 4) push32(c, v); else x86_push16(c, (uint16_t)v);
}

static uint32_t popn(struct x86 *c, int sz)
{
    return sz == 4 ? pop32(c) : x86_pop16(c);
}

void x86_interrupt(struct x86 *c, uint8_t v)
{
    uint32_t vec = (uint32_t)v * 4;

    if (c->pm && c->pmint) {
        c->pmint(c->ctx, c, v, X86_SOFT, 0);
        c->halted = 0;
        return;
    }

    x86_push16(c, (uint16_t)c->fl);
    x86_push16(c, c->sr[X86_CS]);
    x86_push16(c, (uint16_t)c->ip);
    c->fl &= ~(IFL | TF);
    c->ip = x86_rd16(c, vec);
    x86_set_seg(c, X86_CS, x86_rd16(c, vec + 2));
    c->halted = 0;
}

/* ------------------------------------------------------------------ */
/* Flags                                                              */
/* ------------------------------------------------------------------ */

static void szp(struct x86 *c, uint32_t r, int sz)
{
    c->fl &= ~(ZF | SF | PF);
    if (!(r & MASK[sz])) c->fl |= ZF;
    if (r & SIGN[sz]) c->fl |= SF;
    if (parity(r)) c->fl |= PF;
}

/* The eight arithmetic operations of the 00h-3Fh block, in that order. */
static uint32_t alu(struct x86 *c, int op, uint32_t a, uint32_t b, int sz)
{
    uint32_t m = MASK[sz], s = SIGN[sz], r = 0, cin;
    uint32_t f = 0;

    a &= m; b &= m;
    switch (op) {
    case 0: case 2: {                           /* ADD ADC */
        uint64_t w;
        cin = op == 2 ? (c->fl & CF) : 0;
        w = (uint64_t)a + b + cin;
        r = (uint32_t)w & m;
        if (w > m) f |= CF;
        if ((a ^ b ^ r) & 0x10) f |= AF;
        if ((a ^ r) & (b ^ r) & s) f |= OF;
        break;
    }
    case 3: case 5: case 7:                     /* SBB SUB CMP */
        cin = op == 3 ? (c->fl & CF) : 0;
        r = (a - b - cin) & m;
        if ((uint64_t)a < (uint64_t)b + cin) f |= CF;
        if ((a ^ b ^ r) & 0x10) f |= AF;
        if ((a ^ b) & (a ^ r) & s) f |= OF;
        break;
    case 1: r = a | b; break;
    case 4: r = a & b; break;
    case 6: r = a ^ b; break;
    }
    c->fl = (c->fl & ~(CF | AF | OF)) | f;
    szp(c, r, sz);
    return r;
}

static uint32_t incdec(struct x86 *c, uint32_t a, int dec, int sz)
{
    uint32_t cf = c->fl & CF;
    uint32_t r = alu(c, dec ? 5 : 0, a, 1, sz);
    c->fl = (c->fl & ~CF) | cf;
    return r;
}

/* ROL ROR RCL RCR SHL SHR SAL SAR, by a count already read. */
static uint32_t shift(struct x86 *c, int op, uint32_t a, uint32_t cnt, int sz)
{
    uint32_t m = MASK[sz], bits = (uint32_t)sz * 8, r = a & m, n, i;
    uint32_t cf = c->fl & CF;

    a &= m;
    cnt &= 0x1F;
    if (!cnt) return a;
    switch (op) {
    case 0:                                     /* ROL */
        n = cnt % bits;
        if (n) r = ((a << n) | (a >> (bits - n))) & m;
        cf = r & 1;
        c->fl = (c->fl & ~(CF | OF)) | cf
              | ((((r >> (bits - 1)) ^ r) & 1) ? OF : 0);
        return r;
    case 1:                                     /* ROR */
        n = cnt % bits;
        if (n) r = ((a >> n) | (a << (bits - n))) & m;
        cf = (r >> (bits - 1)) & 1;
        c->fl = (c->fl & ~(CF | OF)) | cf
              | ((((r >> (bits - 1)) ^ (r >> (bits - 2))) & 1) ? OF : 0);
        return r;
    case 2:                                     /* RCL */
        n = sz == 4 ? cnt : cnt % (bits + 1);
        for (i = 0; i < n; i++) {
            uint32_t out = (r >> (bits - 1)) & 1;
            r = ((r << 1) | cf) & m;
            cf = out;
        }
        c->fl = (c->fl & ~(CF | OF)) | cf
              | ((((r >> (bits - 1)) ^ cf) & 1) ? OF : 0);
        return r;
    case 3:                                     /* RCR */
        n = sz == 4 ? cnt : cnt % (bits + 1);
        for (i = 0; i < n; i++) {
            uint32_t out = r & 1;
            r = (r >> 1) | (cf << (bits - 1));
            cf = out;
        }
        c->fl = (c->fl & ~(CF | OF)) | cf
              | ((((r >> (bits - 1)) ^ (r >> (bits - 2))) & 1) ? OF : 0);
        return r;
    case 4: case 6: {                           /* SHL SAL */
        uint64_t w = (uint64_t)a << cnt;
        r = (uint32_t)w & m;
        cf = (uint32_t)(w >> bits) & 1;
        c->fl = (c->fl & ~(CF | OF | AF)) | cf
              | ((((r >> (bits - 1)) ^ cf) & 1) ? OF : 0);
        break;
    }
    case 5:                                     /* SHR */
        cf = (uint32_t)(((uint64_t)a >> (cnt - 1)) & 1);
        r = (uint32_t)(((uint64_t)a >> cnt) & m);
        c->fl = (c->fl & ~(CF | OF | AF)) | cf
              | ((a & SIGN[sz]) ? OF : 0);
        break;
    case 7: {                                   /* SAR */
        int64_t sa = (a & SIGN[sz]) ? (int64_t)a - ((int64_t)m + 1) : (int64_t)a;
        if (cnt > 63) cnt = 63;
        cf = (uint32_t)((sa >> (cnt - 1)) & 1);
        r = (uint32_t)(sa >> cnt) & m;
        c->fl = (c->fl & ~(CF | OF | AF)) | cf;
        break;
    }
    }
    szp(c, r, sz);
    return r;
}

/* SHLD and SHRD: `a` takes bits from `b`. */
static uint32_t dshift(struct x86 *c, int right, uint32_t a, uint32_t b,
                       uint32_t cnt, int sz)
{
    uint32_t bits = (uint32_t)sz * 8, m = MASK[sz], r, cf;

    cnt &= 0x1F;
    if (!cnt) return a & m;
    a &= m; b &= m;
    if (cnt > bits) return a;                   /* undefined: leave it */
    if (!right) {
        uint64_t w = ((uint64_t)a << bits | b) << cnt;
        r = (uint32_t)(w >> bits) & m;
        cf = (a >> (bits - cnt)) & 1;
    } else {
        uint64_t w = ((uint64_t)b << bits | a) >> cnt;
        r = (uint32_t)w & m;
        cf = (a >> (cnt - 1)) & 1;
    }
    c->fl = (c->fl & ~(CF | OF | AF)) | cf
          | (((r ^ a) & SIGN[sz]) ? OF : 0);
    szp(c, r, sz);
    return r;
}

static int cond(struct x86 *c, int cc)
{
    uint32_t f = c->fl;
    int v;

    switch (cc >> 1) {
    case 0: v = !!(f & OF); break;
    case 1: v = !!(f & CF); break;
    case 2: v = !!(f & ZF); break;
    case 3: v = !!(f & (CF | ZF)); break;
    case 4: v = !!(f & SF); break;
    case 5: v = !!(f & PF); break;
    case 6: v = !!(f & SF) != !!(f & OF); break;
    default: v = (f & ZF) || (!!(f & SF) != !!(f & OF)); break;
    }
    return (cc & 1) ? !v : v;
}

/* ------------------------------------------------------------------ */
/* Decoding                                                           */
/* ------------------------------------------------------------------ */

struct op {
    int os, as;                 /* operand and address size, 2 or 4   */
    int seg;                    /* override, or -1                    */
    int rep;                    /* 0, 0xF2 or 0xF3                    */
    int mod, reg, rm;
    uint32_t off;
    int eseg;
    uint32_t start;             /* IP of the first prefix             */
};

static void modrm(struct x86 *c, struct op *o)
{
    uint8_t m = f8(c);
    uint32_t off = 0;
    int dseg = X86_DS;

    o->mod = m >> 6;
    o->reg = (m >> 3) & 7;
    o->rm = m & 7;
    if (o->mod == 3) return;

    if (o->as == 2) {
        uint32_t bx = c->r[X86_BX] & 0xFFFF, bp = c->r[X86_BP] & 0xFFFF;
        uint32_t si = c->r[X86_SI] & 0xFFFF, di = c->r[X86_DI] & 0xFFFF;
        switch (o->rm) {
        case 0: off = bx + si; break;
        case 1: off = bx + di; break;
        case 2: off = bp + si; dseg = X86_SS; break;
        case 3: off = bp + di; dseg = X86_SS; break;
        case 4: off = si; break;
        case 5: off = di; break;
        case 6:
            if (o->mod == 0) off = f16(c);
            else { off = bp; dseg = X86_SS; }
            break;
        default: off = bx; break;
        }
        if (o->mod == 1) off += (uint32_t)(int32_t)(int8_t)f8(c);
        else if (o->mod == 2) off += f16(c);
        off &= 0xFFFF;
    } else {
        int base = o->rm;
        if (o->rm == 4) {
            uint8_t sib = f8(c);
            int idx = (sib >> 3) & 7, sc = sib >> 6;
            base = sib & 7;
            if (idx != 4) off = c->r[idx] << sc;
            if (base == 5 && o->mod == 0) off += f32(c);
            else {
                off += c->r[base];
                if (base == X86_SP || base == X86_BP) dseg = X86_SS;
            }
        } else if (o->rm == 5 && o->mod == 0) {
            off = f32(c);
        } else {
            off = c->r[base];
            if (base == X86_BP) dseg = X86_SS;
        }
        if (o->mod == 1) off += (uint32_t)(int32_t)(int8_t)f8(c);
        else if (o->mod == 2) off += f32(c);
    }
    o->off = off;
    o->eseg = o->seg >= 0 ? o->seg : dseg;
}

static uint32_t ea(struct x86 *c, struct op *o)
{
    return c->base[o->eseg] + o->off;
}

static uint32_t get_rm(struct x86 *c, struct op *o, int sz)
{
    if (o->mod == 3) return rget(c, o->rm, sz);
    return rdn(c, ea(c, o), sz);
}

static void put_rm(struct x86 *c, struct op *o, int sz, uint32_t v)
{
    if (o->mod == 3) rset(c, o->rm, sz, v);
    else wrn(c, ea(c, o), v, sz);
}

#define CR0_MP 0x02u
#define CR0_EM 0x04u
#define CR0_TS 0x08u
#define CR0_NE 0x20u

/* CR0 as a program reads it: ET set, as a 386's reset left it with an
   80387 socket - its EM saying whether one is used - and PE set in real
   mode as well, as for a program in V86 mode under a host, which is what
   X86_IOPL says too. CauseWay takes PE clear to mean a bare machine and
   switches modes itself, never asking for the DPMI this machine offers;
   a raw switch could not work here anyway. */
static uint32_t cr0_now(struct x86 *c)
{
    return c->cr0 | 0x10u | 1u;
}

static void bad(struct x86 *c, struct op *o)
{
    uint32_t i;

    c->bad_cs = c->sr[X86_CS];
    c->bad_ip = o->start;
    for (i = 0; i < 4; i++)
        c->bad[i] = x86_rd8(c, c->base[X86_CS] + ((o->start + i) & c->ipmask));
    c->bads++;
    x86_fault(c, 6, 0);
}

static void divide_error(struct x86 *c, struct op *o)
{
    (void)o;
    x86_fault(c, 0, 0);                         /* 286 and later: at the DIV */
}

static void jump_rel(struct x86 *c, struct op *o, int32_t d)
{
    /* A 16-bit operand truncates EIP; in real mode IP is 16 bits anyway. */
    c->ip = (c->ip + (uint32_t)d) & (o->os == 4 ? c->ipmask : 0xFFFFu);
}

/* ------------------------------------------------------------------ */
/* MUL, IMUL, DIV, IDIV                                               */
/* ------------------------------------------------------------------ */

static void mul(struct x86 *c, uint32_t b, int sz, int sgn)
{
    int hi;

    if (sz == 1) {
        uint32_t a = c->r[X86_AX] & 0xFF;
        uint32_t r;
        if (sgn) {
            int32_t p = (int32_t)(int8_t)a * (int32_t)(int8_t)b;
            r = (uint32_t)p & 0xFFFF;
            hi = p != (int32_t)(int8_t)p;
        } else {
            r = a * (b & 0xFF);
            hi = (r >> 8) != 0;
        }
        rset(c, X86_AX, 2, r);
    } else if (sz == 2) {
        uint32_t a = c->r[X86_AX] & 0xFFFF, r;
        if (sgn) {
            int32_t p = (int32_t)(int16_t)a * (int32_t)(int16_t)b;
            r = (uint32_t)p;
            hi = p != (int32_t)(int16_t)p;
        } else {
            r = a * (b & 0xFFFF);
            hi = (r >> 16) != 0;
        }
        rset(c, X86_AX, 2, r);
        rset(c, X86_DX, 2, r >> 16);
    } else {
        uint64_t r;
        if (sgn) {
            int64_t p = (int64_t)(int32_t)c->r[X86_AX] * (int64_t)(int32_t)b;
            r = (uint64_t)p;
            hi = p != (int64_t)(int32_t)p;
        } else {
            r = (uint64_t)c->r[X86_AX] * b;
            hi = (r >> 32) != 0;
        }
        c->r[X86_AX] = (uint32_t)r;
        c->r[X86_DX] = (uint32_t)(r >> 32);
    }
    c->fl &= ~(CF | OF);
    if (hi) c->fl |= CF | OF;
}

/* IMUL with an explicit destination: the 186's three-operand form and
   the 386's 0F AF. Only CF and OF mean anything. */
static uint32_t imul2(struct x86 *c, uint32_t a, uint32_t b, int sz)
{
    int64_t p;
    int hi;

    if (sz == 2) {
        p = (int64_t)(int16_t)a * (int16_t)b;
        hi = p != (int16_t)p;
    } else {
        p = (int64_t)(int32_t)a * (int32_t)b;
        hi = p != (int32_t)p;
    }
    c->fl &= ~(CF | OF);
    if (hi) c->fl |= CF | OF;
    return (uint32_t)p & MASK[sz];
}

static int divide(struct x86 *c, uint32_t b, int sz, int sgn)
{
    if (sz == 1) {
        uint32_t a = c->r[X86_AX] & 0xFFFF;
        b &= 0xFF;
        if (!b) return -1;
        if (sgn) {
            int32_t q = (int32_t)(int16_t)a / (int8_t)b;
            int32_t rm = (int32_t)(int16_t)a % (int8_t)b;
            if (q > 127 || q < -128) return -1;
            rset(c, X86_AX, 2, ((uint32_t)rm & 0xFF) << 8 | ((uint32_t)q & 0xFF));
        } else {
            uint32_t q = a / b;
            if (q > 0xFF) return -1;
            rset(c, X86_AX, 2, (a % b) << 8 | q);
        }
    } else if (sz == 2) {
        uint32_t a = (c->r[X86_DX] & 0xFFFF) << 16 | (c->r[X86_AX] & 0xFFFF);
        b &= 0xFFFF;
        if (!b) return -1;
        if (sgn) {
            int32_t q, rm;
            if ((int32_t)a == (int32_t)0x80000000 && (int16_t)b == -1) return -1;
            q = (int32_t)a / (int16_t)b;
            rm = (int32_t)a % (int16_t)b;
            if (q > 32767 || q < -32768) return -1;
            rset(c, X86_AX, 2, (uint32_t)q);
            rset(c, X86_DX, 2, (uint32_t)rm);
        } else {
            uint32_t q = a / b;
            if (q > 0xFFFF) return -1;
            rset(c, X86_AX, 2, q);
            rset(c, X86_DX, 2, a % b);
        }
    } else {
        uint64_t a = (uint64_t)c->r[X86_DX] << 32 | c->r[X86_AX];
        if (!b) return -1;
        if (sgn) {
            int64_t q, rm;
            if ((int64_t)a == (int64_t)0x8000000000000000ull) return -1;
            q = (int64_t)a / (int32_t)b;
            rm = (int64_t)a % (int32_t)b;
            if (q > 0x7FFFFFFFll || q < -0x80000000ll) return -1;
            c->r[X86_AX] = (uint32_t)q;
            c->r[X86_DX] = (uint32_t)rm;
        } else {
            uint64_t q = a / b;
            if (q > 0xFFFFFFFFull) return -1;
            c->r[X86_AX] = (uint32_t)q;
            c->r[X86_DX] = (uint32_t)(a % b);
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* String instructions                                                */
/* ------------------------------------------------------------------ */

static void port_out(struct x86 *c, uint16_t port, uint32_t v, int sz)
{
    int i;
    for (i = 0; i < sz; i++) c->out(c->ctx, (uint16_t)(port + i), (uint8_t)(v >> (8 * i)));
}

static uint32_t port_in(struct x86 *c, uint16_t port, int sz)
{
    uint32_t v = 0;
    int i;
    for (i = 0; i < sz; i++) v |= (uint32_t)c->in(c->ctx, (uint16_t)(port + i)) << (8 * i);
    return v;
}

static void string(struct x86 *c, struct op *o, uint8_t opc)
{
    int sz = (opc & 1) ? o->os : 1;
    uint32_t am = o->as == 4 ? 0xFFFFFFFFu : 0xFFFFu;
    uint32_t step = (c->fl & DF) ? (uint32_t)-sz : (uint32_t)sz;
    int sseg = o->seg >= 0 ? o->seg : X86_DS;
    uint32_t si, di, cx, v;

    if (o->rep && !(c->r[X86_CX] & am)) return;
    for (;;) {
        si = c->r[X86_SI] & am;
        di = c->r[X86_DI] & am;
        switch (opc) {
        case 0xA4: case 0xA5:                   /* MOVS */
            wrn(c, c->base[X86_ES] + di, rdn(c, c->base[sseg] + si, sz), sz);
            si += step; di += step;
            break;
        case 0xA6: case 0xA7:                   /* CMPS */
            v = rdn(c, c->base[sseg] + si, sz);
            alu(c, 7, v, rdn(c, c->base[X86_ES] + di, sz), sz);
            si += step; di += step;
            break;
        case 0xAA: case 0xAB:                   /* STOS */
            wrn(c, c->base[X86_ES] + di, rget(c, X86_AX, sz), sz);
            di += step;
            break;
        case 0xAC: case 0xAD:                   /* LODS */
            rset(c, X86_AX, sz, rdn(c, c->base[sseg] + si, sz));
            si += step;
            break;
        case 0xAE: case 0xAF:                   /* SCAS */
            alu(c, 7, rget(c, X86_AX, sz), rdn(c, c->base[X86_ES] + di, sz), sz);
            di += step;
            break;
        case 0x6C: case 0x6D:                   /* INS */
            wrn(c, c->base[X86_ES] + di,
                port_in(c, (uint16_t)c->r[X86_DX], sz), sz);
            di += step;
            break;
        case 0x6E: case 0x6F:                   /* OUTS */
            port_out(c, (uint16_t)c->r[X86_DX], rdn(c, c->base[sseg] + si, sz), sz);
            si += step;
            break;
        }
        c->r[X86_SI] = (c->r[X86_SI] & ~am) | (si & am);
        c->r[X86_DI] = (c->r[X86_DI] & ~am) | (di & am);
        if (!o->rep) return;
        cx = (c->r[X86_CX] - 1) & am;
        c->r[X86_CX] = (c->r[X86_CX] & ~am) | cx;
        if (!cx) return;
        if (opc == 0xA6 || opc == 0xA7 || opc == 0xAE || opc == 0xAF) {
            if (o->rep == 0xF3 && !(c->fl & ZF)) return;
            if (o->rep == 0xF2 && (c->fl & ZF)) return;
        }
    }
}

/* ------------------------------------------------------------------ */
/* The 0Fh page                                                       */
/* ------------------------------------------------------------------ */

static void bitop(struct x86 *c, struct op *o, int which, uint32_t bit, int reg_bit)
{
    int sz = o->os;
    uint32_t bits = (uint32_t)sz * 8, v, mask;
    uint32_t lin = 0;

    if (o->mod == 3) {
        bit &= bits - 1;
        v = rget(c, o->rm, sz);
    } else {
        int32_t disp = 0;
        if (reg_bit) {
            /* A register bit offset reaches outside the operand. */
            if (sz == 2) disp = (int32_t)(int16_t)bit >> 4;
            else disp = (int32_t)bit >> 5;
            disp *= sz;
        }
        bit &= bits - 1;
        lin = ea(c, o) + (uint32_t)disp;
        v = rdn(c, lin, sz);
    }
    mask = 1u << bit;
    c->fl = (c->fl & ~CF) | ((v & mask) ? CF : 0);
    switch (which) {
    case 0: return;                             /* BT  */
    case 1: v |= mask; break;                   /* BTS */
    case 2: v &= ~mask; break;                  /* BTR */
    case 3: v ^= mask; break;                   /* BTC */
    }
    if (o->mod == 3) rset(c, o->rm, sz, v);
    else wrn(c, lin, v, sz);
}

static void page0f(struct x86 *c, struct op *o)
{
    uint8_t b = f8(c);
    int sz = o->os;
    uint32_t v;

    if (b >= 0x80 && b <= 0x8F) {               /* Jcc rel16/32 */
        int32_t d = o->os == 4 ? (int32_t)f32(c) : (int16_t)f16(c);
        if (cond(c, b & 15)) jump_rel(c, o, d);
        return;
    }
    if (b >= 0x90 && b <= 0x9F) {               /* SETcc */
        modrm(c, o);
        put_rm(c, o, 1, (uint32_t)cond(c, b & 15));
        return;
    }
    switch (b) {
    case 0x00:                                  /* SLDT STR LLDT LTR VERR VERW */
        modrm(c, o);
        if (!c->pm) { bad(c, o); return; }
        if (o->reg < 2) { put_rm(c, o, 2, 0); return; }
        if (o->reg == 4 || o->reg == 5) {
            uint32_t base, limit; int big; uint8_t acc;
            uint16_t sel = (uint16_t)get_rm(c, o, 2);
            int ok = (sel & 0xFFFC) && c->desc
                     && c->desc(c->ctx, sel, &base, &limit, &big, &acc) == 0;
            /* readable is data or readable code; writable is data, RW */
            if (ok && o->reg == 4) ok = !(acc & 8) || (acc & 2);
            if (ok && o->reg == 5) ok = !(acc & 8) && (acc & 2);
            c->fl = (c->fl & ~ZF) | (ok ? ZF : 0);
            return;
        }
        bad(c, o);
        return;
    case 0x02: case 0x03: {                     /* LAR LSL */
        uint32_t base, limit; int big; uint8_t acc;
        uint16_t sel;
        modrm(c, o);
        if (!c->pm) { bad(c, o); return; }
        sel = (uint16_t)get_rm(c, o, 2);
        if (!(sel & 0xFFFC) || !c->desc
            || c->desc(c->ctx, sel, &base, &limit, &big, &acc) != 0) {
            c->fl &= ~ZF;
            return;
        }
        c->fl |= ZF;
        if (b == 0x02)
            rset(c, o->reg, sz, ((uint32_t)acc << 8 | (big ? 0x00400000u : 0)
                                 | (limit > 0xFFFFF ? 0x00800000u : 0)) & MASK[sz]);
        else
            rset(c, o->reg, sz, limit);
        return;
    }
    case 0x01:
        modrm(c, o);
        switch (o->reg) {
        case 0: case 1:                         /* SGDT SIDT: real mode's */
            if (o->mod == 3) { bad(c, o); return; }
            x86_wr16(c, ea(c, o), 0x03FF);
            wr32(c, ea(c, o) + 2, 0);
            return;
        case 4:                                 /* SMSW: a 386; PE set */
            put_rm(c, o, 2, (uint16_t)cr0_now(c));
            return;
        case 6: {                               /* LMSW */
            uint32_t v = get_rm(c, o, 2);
            if ((v & 1) && !c->pm) { bad(c, o); return; }
            c->cr0 = (c->cr0 & ~0x0Eu) | (v & 0x0Eu);
            return;
        }
        }
        bad(c, o);
        return;
    case 0x06: c->cr0 &= ~CR0_TS; return;      /* CLTS */
    case 0x20:                                  /* MOV r32, CRn */
        modrm(c, o);
        c->r[o->rm] = o->reg == 0 ? cr0_now(c) : 0;
        return;
    case 0x22:                                  /* MOV CRn, r32 */
        modrm(c, o);
        /*
         * **A DPMI CLIENT MAY WRITE CR0**, because DOS/4GW ran its client
         * at ring 0 and Watcom's runtime counts on it: with no
         * coprocessor it sets EM so its own emulator gets the x87
         * instructions as #NM. PE stays what pm says - entering protected
         * mode from real mode is still the extender's business, and a
         * client clearing it is ignored, as a host ignored it.
         */
        if (o->reg == 0) {
            uint32_t v = c->r[o->rm];
            if ((v & 1) && !c->pm) { bad(c, o); return; }
            c->cr0 = v & (CR0_MP | CR0_EM | CR0_TS | CR0_NE);
        }
        return;
    case 0xA0: pushn(c, c->sr[X86_FS], sz); return;
    case 0xA1: lseg(c, X86_FS, (uint16_t)popn(c, sz)); return;
    case 0xA8: pushn(c, c->sr[X86_GS], sz); return;
    case 0xA9: lseg(c, X86_GS, (uint16_t)popn(c, sz)); return;
    case 0xA3: modrm(c, o); bitop(c, o, 0, rget(c, o->reg, sz), 1); return;
    case 0xAB: modrm(c, o); bitop(c, o, 1, rget(c, o->reg, sz), 1); return;
    case 0xB3: modrm(c, o); bitop(c, o, 2, rget(c, o->reg, sz), 1); return;
    case 0xBB: modrm(c, o); bitop(c, o, 3, rget(c, o->reg, sz), 1); return;
    case 0xBA:
        modrm(c, o);
        if (o->reg < 4) { bad(c, o); return; }
        bitop(c, o, o->reg - 4, f8(c), 0);
        return;
    case 0xA4: case 0xA5: case 0xAC: case 0xAD: {
        uint32_t cnt, a;
        modrm(c, o);
        cnt = (b & 1) ? (c->r[X86_CX] & 0xFF) : 0;
        a = get_rm(c, o, sz);
        if (!(b & 1)) cnt = f8(c);
        put_rm(c, o, sz, dshift(c, b >= 0xAC, a, rget(c, o->reg, sz), cnt, sz));
        return;
    }
    case 0xAF:
        modrm(c, o);
        rset(c, o->reg, sz, imul2(c, rget(c, o->reg, sz), get_rm(c, o, sz), sz));
        return;
    case 0xB2: case 0xB4: case 0xB5: {          /* LSS LFS LGS */
        uint32_t lin;
        int s = b == 0xB2 ? X86_SS : b == 0xB4 ? X86_FS : X86_GS;
        modrm(c, o);
        if (o->mod == 3) { bad(c, o); return; }
        lin = ea(c, o);
        if (lseg(c, s, x86_rd16(c, lin + (uint32_t)sz)) != 0) return;
        rset(c, o->reg, sz, rdn(c, lin, sz));
        if (s == X86_SS) c->inhibit = 1;
        return;
    }
    case 0xB6: case 0xB7: case 0xBE: case 0xBF: {
        int from = (b & 1) ? 2 : 1;
        modrm(c, o);
        v = get_rm(c, o, from);
        if (b >= 0xBE) v = from == 1 ? (uint32_t)(int32_t)(int8_t)v
                                     : (uint32_t)(int32_t)(int16_t)v;
        rset(c, o->reg, sz, v);
        return;
    }
    case 0xBC: case 0xBD: {                     /* BSF BSR */
        int i;
        modrm(c, o);
        v = get_rm(c, o, sz);
        if (!v) { c->fl |= ZF; return; }
        c->fl &= ~ZF;
        if (b == 0xBC) { for (i = 0; !(v & (1u << i)); i++) ; }
        else { for (i = sz * 8 - 1; !(v & (1u << i)); i--) ; }
        rset(c, o->reg, sz, (uint32_t)i);
        return;
    }
    }
    bad(c, o);
}

/* ------------------------------------------------------------------ */
/* One instruction                                                    */
/* ------------------------------------------------------------------ */

static void step(struct x86 *c)
{
    struct op o;
    uint8_t b;
    uint32_t v, a;
    int sz, i;

    o.os = o.as = c->big[X86_CS] ? 4 : 2;      /* a 32-bit code segment's */
    o.seg = -1; o.rep = 0;
    o.mod = 3; o.reg = 0; o.rm = 0; o.off = 0; o.eseg = X86_DS;
    o.start = c->start = c->ip;
    c->start_sp = c->r[X86_SP];

    for (i = 0; i < 15; i++) {
        b = f8(c);
        switch (b) {
        case 0x26: o.seg = X86_ES; continue;
        case 0x2E: o.seg = X86_CS; continue;
        case 0x36: o.seg = X86_SS; continue;
        case 0x3E: o.seg = X86_DS; continue;
        case 0x64: o.seg = X86_FS; continue;
        case 0x65: o.seg = X86_GS; continue;
        case 0x66: o.os = c->big[X86_CS] ? 2 : 4; continue;
        case 0x67: o.as = c->big[X86_CS] ? 2 : 4; continue;
        case 0xF0: continue;
        case 0xF2: case 0xF3: o.rep = b; continue;
        }
        break;
    }

    if (b < 0x40 && (b & 7) < 6) {             /* the ALU block */
        int op = b >> 3;
        sz = (b & 1) ? o.os : 1;
        switch (b & 7) {
        case 0: case 1:
            modrm(c, &o);
            v = alu(c, op, get_rm(c, &o, sz), rget(c, o.reg, sz), sz);
            if (op != 7) put_rm(c, &o, sz, v);
            return;
        case 2: case 3:
            modrm(c, &o);
            v = alu(c, op, rget(c, o.reg, sz), get_rm(c, &o, sz), sz);
            if (op != 7) rset(c, o.reg, sz, v);
            return;
        case 4: case 5:
            v = alu(c, op, rget(c, X86_AX, sz), fimm(c, sz), sz);
            if (op != 7) rset(c, X86_AX, sz, v);
            return;
        }
    }

    switch (b) {
    case 0x06: pushn(c, c->sr[X86_ES], o.os); return;
    case 0x07: lseg(c, X86_ES, (uint16_t)popn(c, o.os)); return;
    case 0x0E: pushn(c, c->sr[X86_CS], o.os); return;
    case 0x0F: page0f(c, &o); return;
    case 0x16: pushn(c, c->sr[X86_SS], o.os); return;
    case 0x17:
        if (lseg(c, X86_SS, (uint16_t)popn(c, o.os)) == 0) c->inhibit = 1;
        return;
    case 0x1E: pushn(c, c->sr[X86_DS], o.os); return;
    case 0x1F: lseg(c, X86_DS, (uint16_t)popn(c, o.os)); return;

    case 0x27: case 0x2F: {                     /* DAA DAS */
        /* DAA drops the first stage's carry when the second does not
           apply; DAS keeps its borrow. The SDM's pseudocode differs in
           exactly that line. */
        uint32_t al = c->r[X86_AX] & 0xFF, old = al, ocf = c->fl & CF, f = 0;
        uint32_t c1 = 0;
        if ((al & 0x0F) > 9 || (c->fl & AF)) {
            if (b == 0x27) { if (al + 6 > 0xFF) c1 = CF; al = (al + 6) & 0xFF; }
            else { if (al < 6) c1 = CF; al = (al - 6) & 0xFF; }
            f |= AF;
        }
        if (old > 0x99 || ocf) {
            al = (b == 0x27 ? al + 0x60 : al - 0x60) & 0xFF;
            f |= CF;
        } else if (b == 0x2F) {
            f |= c1;
        }
        rset(c, X86_AX, 1, al);
        c->fl = (c->fl & ~(CF | AF)) | (f & (CF | AF));
        szp(c, al, 1);
        return;
    }
    case 0x37: case 0x3F: {                     /* AAA AAS */
        uint32_t ax = c->r[X86_AX] & 0xFFFF;
        if ((ax & 0x0F) > 9 || (c->fl & AF)) {
            if (b == 0x37) ax = (ax + 0x106) & 0xFFFF;
            else { ax = (ax - 6) & 0xFFFF; ax = (ax - 0x100) & 0xFFFF; }
            c->fl |= AF | CF;
        } else {
            c->fl &= ~(AF | CF);
        }
        rset(c, X86_AX, 2, ax & 0xFF0F);
        return;
    }

    case 0x40: case 0x41: case 0x42: case 0x43:
    case 0x44: case 0x45: case 0x46: case 0x47:
        rset(c, b & 7, o.os, incdec(c, rget(c, b & 7, o.os), 0, o.os));
        return;
    case 0x48: case 0x49: case 0x4A: case 0x4B:
    case 0x4C: case 0x4D: case 0x4E: case 0x4F:
        rset(c, b & 7, o.os, incdec(c, rget(c, b & 7, o.os), 1, o.os));
        return;
    case 0x50: case 0x51: case 0x52: case 0x53:
    case 0x55: case 0x56: case 0x57:
        pushn(c, rget(c, b & 7, o.os), o.os);
        return;
    case 0x54:                                  /* PUSH SP: the new value on 8086, old on 286+ */
        pushn(c, rget(c, X86_SP, o.os), o.os);
        return;
    case 0x58: case 0x59: case 0x5A: case 0x5B:
    case 0x5C: case 0x5D: case 0x5E: case 0x5F:
        v = popn(c, o.os);
        rset(c, b & 7, o.os, v);
        return;
    case 0x60: {                                /* PUSHA */
        uint32_t sp = rget(c, X86_SP, o.os);
        for (i = 0; i < 8; i++) pushn(c, i == X86_SP ? sp : rget(c, i, o.os), o.os);
        return;
    }
    case 0x61:                                  /* POPA */
        for (i = 7; i >= 0; i--) {
            v = popn(c, o.os);
            if (i != X86_SP) rset(c, i, o.os, v);
        }
        return;
    case 0x63:                                  /* ARPL, protected mode's */
        if (!c->pm) { bad(c, &o); return; }
        modrm(c, &o);
        a = get_rm(c, &o, 2);
        v = rget(c, o.reg, 2);
        if ((a & 3) < (v & 3)) {
            put_rm(c, &o, 2, (a & ~3u) | (v & 3));
            c->fl |= ZF;
        } else {
            c->fl &= ~ZF;
        }
        return;
    case 0x62: {                                /* BOUND */
        int32_t lo, hi, x;
        modrm(c, &o);
        if (o.mod == 3) { bad(c, &o); return; }
        if (o.os == 2) {
            lo = (int16_t)x86_rd16(c, ea(c, &o));
            hi = (int16_t)x86_rd16(c, ea(c, &o) + 2);
            x = (int16_t)rget(c, o.reg, 2);
        } else {
            lo = (int32_t)rd32(c, ea(c, &o));
            hi = (int32_t)rd32(c, ea(c, &o) + 4);
            x = (int32_t)c->r[o.reg];
        }
        if (x < lo || x > hi) x86_fault(c, 5, 0);
        return;
    }
    case 0x68: pushn(c, fimm(c, o.os), o.os); return;
    case 0x6A: pushn(c, (uint32_t)(int32_t)(int8_t)f8(c), o.os); return;
    case 0x69: case 0x6B:
        modrm(c, &o);
        a = get_rm(c, &o, o.os);
        v = b == 0x69 ? fimm(c, o.os) : (uint32_t)(int32_t)(int8_t)f8(c);
        rset(c, o.reg, o.os, imul2(c, a, v, o.os));
        return;
    case 0x6C: case 0x6D: case 0x6E: case 0x6F:
        string(c, &o, b);
        return;
    case 0x70: case 0x71: case 0x72: case 0x73: case 0x74: case 0x75: case 0x76: case 0x77:
    case 0x78: case 0x79: case 0x7A: case 0x7B: case 0x7C: case 0x7D: case 0x7E: case 0x7F: {
        int8_t d = (int8_t)f8(c);
        if (cond(c, b & 15)) jump_rel(c, &o, d);
        return;
    }

    case 0x80: case 0x81: case 0x82: case 0x83:
        sz = (b & 1) ? o.os : 1;
        modrm(c, &o);
        a = get_rm(c, &o, sz);
        v = b == 0x83 ? (uint32_t)(int32_t)(int8_t)f8(c) : fimm(c, sz);
        v = alu(c, o.reg, a, v, sz);
        if (o.reg != 7) put_rm(c, &o, sz, v);
        return;
    case 0x84: case 0x85:
        sz = (b & 1) ? o.os : 1;
        modrm(c, &o);
        alu(c, 4, get_rm(c, &o, sz), rget(c, o.reg, sz), sz);
        return;
    case 0x86: case 0x87:
        sz = (b & 1) ? o.os : 1;
        modrm(c, &o);
        v = get_rm(c, &o, sz);
        put_rm(c, &o, sz, rget(c, o.reg, sz));
        rset(c, o.reg, sz, v);
        return;
    case 0x88: case 0x89:
        sz = (b & 1) ? o.os : 1;
        modrm(c, &o);
        put_rm(c, &o, sz, rget(c, o.reg, sz));
        return;
    case 0x8A: case 0x8B:
        sz = (b & 1) ? o.os : 1;
        modrm(c, &o);
        rset(c, o.reg, sz, get_rm(c, &o, sz));
        return;
    case 0x8C:
        modrm(c, &o);
        if (o.reg > 5) { bad(c, &o); return; }
        put_rm(c, &o, o.mod == 3 ? o.os : 2, c->sr[o.reg]);
        return;
    case 0x8D:
        modrm(c, &o);
        if (o.mod == 3) { bad(c, &o); return; }
        rset(c, o.reg, o.os, o.off);
        return;
    case 0x8E:
        modrm(c, &o);
        if (o.reg > 5 || o.reg == X86_CS) { bad(c, &o); return; }
        if (lseg(c, o.reg, (uint16_t)get_rm(c, &o, 2)) == 0 && o.reg == X86_SS)
            c->inhibit = 1;
        return;
    case 0x8F:
        /* POP r/m: the address is formed after SP has moved. */
        v = popn(c, o.os);
        modrm(c, &o);
        put_rm(c, &o, o.os, v);
        return;
    case 0x90:
        return;
    case 0x91: case 0x92: case 0x93: case 0x94: case 0x95: case 0x96: case 0x97:
        v = rget(c, X86_AX, o.os);
        rset(c, X86_AX, o.os, rget(c, b & 7, o.os));
        rset(c, b & 7, o.os, v);
        return;
    case 0x98:                                  /* CBW CWDE */
        if (o.os == 2) rset(c, X86_AX, 2, (uint32_t)(int32_t)(int8_t)c->r[X86_AX]);
        else c->r[X86_AX] = (uint32_t)(int32_t)(int16_t)c->r[X86_AX];
        return;
    case 0x99:                                  /* CWD CDQ */
        if (o.os == 2) rset(c, X86_DX, 2, (c->r[X86_AX] & 0x8000) ? 0xFFFF : 0);
        else c->r[X86_DX] = (c->r[X86_AX] & 0x80000000u) ? 0xFFFFFFFFu : 0;
        return;
    case 0x9A: {                                /* CALL far */
        uint32_t ip = fimm(c, o.os), oip;
        uint16_t cs = f16(c), ocs = c->sr[X86_CS];
        oip = c->ip;
        if (lseg(c, X86_CS, cs) != 0) return;
        pushn(c, ocs, o.os);
        pushn(c, oip, o.os);
        c->ip = ip & c->ipmask;
        return;
    }
    case 0x9B:                                  /* WAIT: no coprocessor */
        if ((c->cr0 & (CR0_MP | CR0_TS)) == (CR0_MP | CR0_TS)) x86_fault(c, 7, 0);
        return;
    case 0x9C:
        if (o.os == 2) x86_push16(c, (uint16_t)c->fl);
        else push32(c, c->fl & 0x00FCFFFFu);
        return;
    case 0x9D: {
        uint32_t wasif = c->fl & IFL;
        /* What a 386 keeps: NT is stored and bit 15 is not, which is how
           a program tells it from a 286 and an 8086; IOPL stays 3, see
           X86_IOPL. AC is not stored, which is how it tells it from a
           486. */
        v = popn(c, o.os);
        c->fl = (c->fl & 0xFFFF0000u) | (v & 0x4FD5u) | X86_IOPL | 2;
        if (!wasif && (c->fl & IFL)) c->inhibit = 1;
        return;
    }
    case 0x9E:                                  /* SAHF */
        c->fl = (c->fl & ~0xD5u) | ((c->r[X86_AX] >> 8) & 0xD5) | 2;
        return;
    case 0x9F:                                  /* LAHF */
        rset(c, 4, 1, (c->fl & 0xD5) | 2);
        return;

    case 0xA0: case 0xA1: case 0xA2: case 0xA3: {
        uint32_t off = o.as == 4 ? f32(c) : f16(c);
        int s = o.seg >= 0 ? o.seg : X86_DS;
        sz = (b & 1) ? o.os : 1;
        if (b < 0xA2) rset(c, X86_AX, sz, rdn(c, c->base[s] + off, sz));
        else wrn(c, c->base[s] + off, rget(c, X86_AX, sz), sz);
        return;
    }
    case 0xA4: case 0xA5: case 0xA6: case 0xA7:
    case 0xAA: case 0xAB: case 0xAC: case 0xAD: case 0xAE: case 0xAF:
        string(c, &o, b);
        return;
    case 0xA8: case 0xA9:
        sz = (b & 1) ? o.os : 1;
        alu(c, 4, rget(c, X86_AX, sz), fimm(c, sz), sz);
        return;
    case 0xB0: case 0xB1: case 0xB2: case 0xB3:
    case 0xB4: case 0xB5: case 0xB6: case 0xB7:
        rset(c, b & 7, 1, f8(c));
        return;
    case 0xB8: case 0xB9: case 0xBA: case 0xBB:
    case 0xBC: case 0xBD: case 0xBE: case 0xBF:
        rset(c, b & 7, o.os, fimm(c, o.os));
        return;

    case 0xC0: case 0xC1: case 0xD0: case 0xD1: case 0xD2: case 0xD3: {
        uint32_t cnt;
        sz = (b & 1) ? o.os : 1;
        modrm(c, &o);
        a = get_rm(c, &o, sz);
        if (b <= 0xC1) cnt = f8(c);
        else if (b <= 0xD1) cnt = 1;
        else cnt = c->r[X86_CX] & 0xFF;
        put_rm(c, &o, sz, shift(c, o.reg, a, cnt, sz));
        return;
    }
    case 0xC2: case 0xC3: {
        uint32_t n = b == 0xC2 ? f16(c) : 0;
        c->ip = popn(c, o.os) & (o.os == 4 ? c->ipmask : 0xFFFFu);
        sp_set(c, c->r[X86_SP] + n);
        return;
    }
    case 0xC4: case 0xC5: {                     /* LES LDS */
        uint32_t lin;
        modrm(c, &o);
        if (o.mod == 3) { bad(c, &o); return; }
        lin = ea(c, &o);
        if (lseg(c, b == 0xC4 ? X86_ES : X86_DS, x86_rd16(c, lin + (uint32_t)o.os)) != 0)
            return;
        rset(c, o.reg, o.os, rdn(c, lin, o.os));
        return;
    }
    case 0xC6: case 0xC7:
        sz = (b & 1) ? o.os : 1;
        modrm(c, &o);
        put_rm(c, &o, sz, fimm(c, sz));
        return;
    case 0xC8: {                                /* ENTER */
        uint16_t n = f16(c);
        uint8_t lvl = f8(c) & 31;
        uint32_t frame, bp = c->r[X86_BP];
        pushn(c, bp, o.os);
        frame = c->r[X86_SP] & c->spmask;
        if (lvl) {
            for (i = 1; i < lvl; i++) {
                bp = (bp - (uint32_t)o.os) & c->spmask;
                pushn(c, rdn(c, c->base[X86_SS] + bp, o.os), o.os);
            }
            pushn(c, frame, o.os);
        }
        rset(c, X86_BP, o.os, frame);
        sp_set(c, c->r[X86_SP] - n);
        return;
    }
    case 0xC9:                                  /* LEAVE */
        sp_set(c, c->r[X86_BP]);
        rset(c, X86_BP, o.os, popn(c, o.os));
        return;
    case 0xCA: case 0xCB: {
        uint32_t n = b == 0xCA ? f16(c) : 0;
        uint32_t ip = popn(c, o.os);
        if (lseg(c, X86_CS, (uint16_t)popn(c, o.os)) != 0) return;
        c->ip = ip & c->ipmask;
        sp_set(c, c->r[X86_SP] + n);
        return;
    }
    case 0xCC: x86_interrupt(c, 3); return;
    case 0xCD:
        v = f8(c);
        /* DPMI 0.9 hands three software interrupts raised in real mode
           to a protected-mode handler as it does a device's: 1Ch, the
           BIOS's timer tick, and 23h and 24h, DOS's Ctrl+C and critical
           error. The host says whether one is hooked. */
        if (!c->pm && c->rmroute && c->pmint && (v == 0x1C || v == 0x23 || v == 0x24)) {
            c->pmint(c->ctx, c, v, X86_SOFT, 0);
            return;
        }
        x86_interrupt(c, (uint8_t)v);
        return;
    case 0xCE: if (c->fl & OF) x86_interrupt(c, 4); return;
    case 0xCF: {                                /* IRET */
        uint32_t ip = popn(c, o.os), fl;
        uint16_t cs = (uint16_t)popn(c, o.os);
        fl = popn(c, o.os);
        if (lseg(c, X86_CS, cs) != 0) return;
        c->ip = ip & c->ipmask;
        c->fl = (c->fl & 0xFFFF0000u) | (fl & 0x4FD5u) | X86_IOPL | 2;
        return;
    }

    case 0xD4: {                                /* AAM */
        uint32_t base = f8(c), al = c->r[X86_AX] & 0xFF;
        if (!base) { divide_error(c, &o); return; }
        rset(c, X86_AX, 2, (al / base) << 8 | (al % base));
        szp(c, al % base, 1);
        return;
    }
    case 0xD5: {                                /* AAD */
        uint32_t base = f8(c), ax = c->r[X86_AX];
        uint32_t al = ((ax & 0xFF) + ((ax >> 8) & 0xFF) * base) & 0xFF;
        rset(c, X86_AX, 2, al);
        szp(c, al, 1);
        return;
    }
    case 0xD6:                                  /* SALC */
        rset(c, X86_AX, 1, (c->fl & CF) ? 0xFF : 0);
        return;
    case 0xD7: {                                /* XLAT */
        int s = o.seg >= 0 ? o.seg : X86_DS;
        uint32_t off = (o.as == 4 ? c->r[X86_BX] : c->r[X86_BX] & 0xFFFF)
                     + (c->r[X86_AX] & 0xFF);
        if (o.as == 2) off &= 0xFFFF;
        rset(c, X86_AX, 1, x86_rd8(c, c->base[s] + off));
        return;
    }
    case 0xD8: case 0xD9: case 0xDA: case 0xDB:
    case 0xDC: case 0xDD: case 0xDE: case 0xDF:
        /* No coprocessor: with EM or TS set the instruction is #NM, which
           is how an emulator gets it; else it does nothing, as on a 386
           with an empty socket, and FNSTSW leaves its operand alone. */
        if (c->cr0 & (CR0_EM | CR0_TS)) { x86_fault(c, 7, 0); return; }
        modrm(c, &o);
        return;

    case 0xE0: case 0xE1: case 0xE2: case 0xE3: {
        int8_t d = (int8_t)f8(c);
        uint32_t am = o.as == 4 ? 0xFFFFFFFFu : 0xFFFFu, cx;
        int take;
        if (b == 0xE3) {
            take = !(c->r[X86_CX] & am);
        } else {
            cx = (c->r[X86_CX] - 1) & am;
            c->r[X86_CX] = (c->r[X86_CX] & ~am) | cx;
            take = cx != 0;
            if (b == 0xE0) take = take && !(c->fl & ZF);
            if (b == 0xE1) take = take && (c->fl & ZF);
        }
        if (take) jump_rel(c, &o, d);
        return;
    }
    case 0xE4: rset(c, X86_AX, 1, port_in(c, f8(c), 1)); return;
    case 0xE5: rset(c, X86_AX, o.os, port_in(c, f8(c), o.os)); return;
    case 0xE6: port_out(c, f8(c), c->r[X86_AX], 1); return;
    case 0xE7: port_out(c, f8(c), c->r[X86_AX], o.os); return;
    case 0xEC: rset(c, X86_AX, 1, port_in(c, (uint16_t)c->r[X86_DX], 1)); return;
    case 0xED: rset(c, X86_AX, o.os, port_in(c, (uint16_t)c->r[X86_DX], o.os)); return;
    case 0xEE: port_out(c, (uint16_t)c->r[X86_DX], c->r[X86_AX], 1); return;
    case 0xEF: port_out(c, (uint16_t)c->r[X86_DX], c->r[X86_AX], o.os); return;
    case 0xE8: {
        int32_t d = o.os == 4 ? (int32_t)f32(c) : (int16_t)f16(c);
        pushn(c, c->ip, o.os);
        jump_rel(c, &o, d);
        return;
    }
    case 0xE9: {
        int32_t d = o.os == 4 ? (int32_t)f32(c) : (int16_t)f16(c);
        jump_rel(c, &o, d);
        return;
    }
    case 0xEA: {
        uint32_t ip = fimm(c, o.os);
        uint16_t cs = f16(c);
        if (lseg(c, X86_CS, cs) != 0) return;
        c->ip = ip & c->ipmask;
        return;
    }
    case 0xEB: jump_rel(c, &o, (int8_t)f8(c)); return;

    case 0xF1:                                  /* the machine's own */
        v = f8(c);
        if (c->trap) c->trap(c->ctx, c, (uint8_t)v);
        return;
    case 0xF4: c->halted = 1; return;
    case 0xF5: c->fl ^= CF; return;
    case 0xF6: case 0xF7:
        sz = (b & 1) ? o.os : 1;
        modrm(c, &o);
        a = get_rm(c, &o, sz);
        switch (o.reg) {
        case 0: case 1: alu(c, 4, a, fimm(c, sz), sz); return;
        case 2: put_rm(c, &o, sz, ~a); return;
        case 3:
            v = alu(c, 5, 0, a, sz);
            put_rm(c, &o, sz, v);
            return;
        case 4: mul(c, a, sz, 0); return;
        case 5: mul(c, a, sz, 1); return;
        case 6: case 7:
            if (divide(c, a, sz, o.reg == 7) != 0) divide_error(c, &o);
            return;
        }
        return;
    case 0xF8: c->fl &= ~CF; return;
    case 0xF9: c->fl |= CF; return;
    case 0xFA: c->fl &= ~IFL; return;
    case 0xFB:
        if (!(c->fl & IFL)) c->inhibit = 1;
        c->fl |= IFL;
        return;
    case 0xFC: c->fl &= ~DF; return;
    case 0xFD: c->fl |= DF; return;
    case 0xFE:
        modrm(c, &o);
        if (o.reg > 1) { bad(c, &o); return; }
        put_rm(c, &o, 1, incdec(c, get_rm(c, &o, 1), o.reg, 1));
        return;
    case 0xFF:
        modrm(c, &o);
        switch (o.reg) {
        case 0: case 1:
            put_rm(c, &o, o.os, incdec(c, get_rm(c, &o, o.os), o.reg, o.os));
            return;
        case 2:
            v = get_rm(c, &o, o.os);
            pushn(c, c->ip, o.os);
            c->ip = v & (o.os == 4 ? c->ipmask : 0xFFFFu);
            return;
        case 3: case 5: {
            uint32_t lin, ip, oip = c->ip;
            uint16_t cs, ocs = c->sr[X86_CS];
            if (o.mod == 3) { bad(c, &o); return; }
            lin = ea(c, &o);
            ip = rdn(c, lin, o.os);
            cs = x86_rd16(c, lin + (uint32_t)o.os);
            if (lseg(c, X86_CS, cs) != 0) return;
            if (o.reg == 3) {
                pushn(c, ocs, o.os);
                pushn(c, oip, o.os);
            }
            c->ip = ip & c->ipmask;
            return;
        }
        case 4:
            c->ip = get_rm(c, &o, o.os) & (o.os == 4 ? c->ipmask : 0xFFFFu);
            return;
        case 6:
            pushn(c, get_rm(c, &o, o.os), o.os);
            return;
        }
        bad(c, &o);
        return;
    }
    bad(c, &o);
}

/*
 * The boot's witness that the kernel's own build of this file runs: the
 * strong check is tools/x86check.c on the host, against the processor,
 * and this asks the same questions of THIS object file, which is built
 * with different flags. Each bit is a value only the right arithmetic
 * reaches.
 */
#ifndef X86_HOST
#include "serial.h"
#include "kalloc.h"

static uint8_t st_in(void *x, uint16_t p) { (void)x; (void)p; return 0xFF; }
static void st_out(void *x, uint16_t p, uint8_t v) { (void)x; (void)p; (void)v; }

void x86_selftest(void)
{
    static const uint8_t prog[] = {
        0xB8, 0x63, 0x01,               /* mov ax,355                 */
        0xBB, 0x10, 0x27,               /* mov bx,10000               */
        0xF7, 0xE3,                     /* mul bx  -> dx:ax 3550000    */
        0xB9, 0x71, 0x00,               /* mov cx,113                 */
        0xF7, 0xF1,                     /* div cx  -> ax 31415        */
        0x89, 0xC6,                     /* mov si,ax                  */
        0xB0, 0x38, 0x04, 0x45,         /* mov al,38h; add al,45h     */
        0x27,                           /* daa     -> al 83h          */
        0x88, 0xC4,                     /* mov ah,al                  */
        0xF9, 0xB0, 0x81, 0xD0, 0xD0,   /* stc; mov al,81h; rcl al,1  -> 03, CF */
        0x0F, 0x92, 0xC2,               /* setb dl                    */
        0x66, 0xB9, 0x00, 0x00, 0x34, 0x12, /* mov ecx,12340000h       */
        0x66, 0x49,                     /* dec ecx -> 1233ffff: a 16-bit
                                           DEC would leave 1234ffff     */
        0xF4,
    };
    struct x86 *c = kalloc(sizeof(struct x86));
    uint8_t *mem = kalloc(X86_MEM);
    uint32_t i, score = 0;

    if (!c || !mem) { kprintf("x86: selftest WRONG, no memory\n"); return; }
    for (i = 0; i < sizeof(*c); i++) ((uint8_t *)c)[i] = 0;
    for (i = 0; i < 0x20000; i++) mem[i] = 0;
    for (i = 0; i < sizeof(prog); i++) mem[0x10000 + i] = prog[i];
    c->mem = mem;
    c->amask = 0xFFFFF;
    c->in = st_in;
    c->out = st_out;
    x86_set_seg(c, X86_CS, 0x1000);
    x86_set_seg(c, X86_SS, 0x0000);
    c->r[X86_SP] = 0x8000;
    c->fl = 2;
    x86_run(c, 100);
    if ((c->r[X86_SI] & 0xFFFF) == 31415) score |= 1;   /* MUL and DIV    */
    if (((c->r[X86_AX] >> 8) & 0xFF) == 0x83) score |= 2; /* DAA            */
    if ((c->r[X86_AX] & 0xFF) == 0x03) score |= 4;      /* RCL with carry */
    if ((c->r[X86_DX] & 0xFF) == 1) score |= 8;         /* the carry out  */
    if (c->r[X86_CX] == 0x1233FFFFu) score |= 16;       /* 66h prefix     */
    if (c->halted && c->ip == sizeof(prog)) score |= 32;
    kprintf("x86: selftest %s, %u of 63\n", score == 63 ? "OK" : "WRONG", score);
    if (score != 63)
        kprintf("x86:   ax %x cx %x dx %x si %x ip %x\n", c->r[X86_AX],
                c->r[X86_CX], c->r[X86_DX], c->r[X86_SI], c->ip);
    kfree(mem);
    kfree(c);
}
#endif

uint32_t x86_run(struct x86 *c, uint32_t n)
{
    uint32_t i;

    if (!c->memsz) c->memsz = X86_MEM;
    if (!c->ipmask) c->ipmask = 0xFFFF;
    if (!c->spmask) c->spmask = 0xFFFF;
    c->fl |= X86_IOPL;
    for (i = 0; i < n && !c->stop; i++) {
        if (c->inhibit) {
            c->inhibit = 0;
        } else if (c->intr && (c->fl & IFL)) {
            int v = c->ack(c->ctx);
            if (v >= 0) {
                if (c->pmint && (c->pm || c->rmroute)) {
                    c->pmint(c->ctx, c, v, X86_HARD, 0);
                    c->halted = 0;
                } else {
                    x86_interrupt(c, (uint8_t)v);
                }
            }
        }
        if (c->halted) break;
        step(c);
        c->count++;
    }
    return i;
}
