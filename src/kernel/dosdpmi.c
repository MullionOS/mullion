/*
 * dosdpmi.c - a DPMI host and an XMS driver for an interpreted DOS
 * program.
 *
 * Milestone 18.11. 18.10's refusal tally said what the real-mode side was
 * asked for and did not have, and two answers came back from more than
 * one game: INT 2Fh 4300h, which is XMS, and 1687h, which is a DPMI host.
 * Jazz Jackrabbit ends at once without the second: it is a Borland
 * Pascal protected-mode program, run by Borland's RTM, which is a DOS
 * extender that needs a DPMI host underneath it - as are PMODE/W's,
 * DOS32A's, CauseWay's and DOS/16M's programs when one is there.
 *
 * **THE CLIENT IS INTERPRETED, NOT RUN NATIVELY**, which is the decision
 * this file rests on and the opposite of 18.3. dpmi.c is the extender for
 * DOS/4GW programs and runs them on the processor, because it loads the
 * LE itself and owns everything: the program never sees real mode. A
 * DPMI client is a real-mode program that switches into protected mode
 * and back, hundreds of times a second - every DOS call it makes goes to
 * real mode - and real mode is x86.c's. Running the protected half
 * natively would mean two processors and two machines - two PICs, two
 * timers, two VGAs - with every switch handing the program's state from
 * one to the other. So x86.c learned protected mode instead, which is a
 * segment load and a default size (see x86_set_seg), and the client runs
 * in the one machine dosrm.c already is: its interrupts come from the
 * same 8259, its screen is the same VGA, its DOS is the same DOS.
 *
 * **WHAT A CLIENT IS GIVEN** is DPMI 0.9, the version every extender of
 * the era was written against, with the 1.0 error codes:
 *
 *   - Descriptors (0000h-000Dh) in a table of this host's, which
 *     x86.c's desc() reads - an LDT nothing but the interpreter consults.
 *   - DOS memory (0100h-0102h) out of dosrm.c's arena chain, and memory
 *     (0500h-0503h) past the first megabyte and its HMA, which the
 *     interpreter's buffer now has. A linear address is an offset into
 *     that buffer: the client is the only thing in it.
 *   - Interrupts: a protected-mode vector table whose every entry starts
 *     as a stub that REFLECTS to real mode, which is what a host did for
 *     every interrupt nobody hooked; exception handlers; and the real-mode
 *     side - a real-mode interrupt or far call (0300h-0302h), real-mode
 *     callbacks (0303h), and the raw mode switch (0305h, 0306h).
 *   - A device interrupt arriving in real mode goes to the client's
 *     protected-mode handler when it has one, as DPMI says it must.
 *
 * Every stub is `F1 nn`, the interpreter's call into the machine, in the
 * BIOS's segment - so a client that asks where its vectors point is told
 * a real address it can chain to, and chaining to it does what the host
 * would have done.
 *
 * **AND XMS, BECAUSE IT IS THE SAME MEMORY.** INT 2Fh 4300h was asked by
 * three of six games, and an XMS block is a run of the same extended
 * memory a DPMI client's 0501h is: one allocator, two front ends.
 */

#include "dosdpmi.h"
#include "x86.h"
#include "serial.h"

#define ROM_SEG     0xF000u
#define ROM         0xF0000u
#define XMEM_LO     0x110000u           /* past the HMA                   */
#define NDESC       8192                /* a whole LDT: RTM uses its top */
#define NBLK        256
#define NSEG        64
#define NDOS        32
#define NCB         16
#define DEPTH       8
#define HOST_PARAS  0x200u              /* the host data a client gives   */
#define RMSTACK     0x400u              /* of it, a real-mode stack a level */
#define HOSTSTK     0x10000u            /* the host's protected-mode stack */
#define HOSTLVL     0x1000u             /* of it, a level                  */

/* Stubs in the BIOS's segment. Real-mode ones are reached at F000:off,
   protected-mode ones through the host's code selector, base F0000. */
#define RM_ENTRY    0x2000              /* F1 D0: the mode switch          */
#define RM_RET      0x2004              /* F1 D1: a real-mode call is done */
#define RM_RAW      0x2008              /* F1 D7: raw switch to PM         */
#define RM_SAVE     0x200C              /* RETF: no state to save          */
#define RM_XMS      0x2010              /* XMS's entry: JMP; F1 DC; RETF   */
#define RM_CB       0x2100              /* F1 D2, four bytes a callback    */
#define PM_IRQRET   0x2800              /* F1 D4: a routed interrupt's end */
#define PM_EXCRET   0x2804              /* F1 D5: an exception handler's   */
#define PM_RAW      0x2808              /* F1 D6: raw switch to real mode  */
#define PM_SAVE     0x280C              /* RETF                            */
#define PM_CBRET    0x2810              /* F1 DB: a callback's end         */
#define PM_VENDOR   0x2814              /* F1 DE RETF: the MS-DOS extensions */
#define PM_VEC      0x3000              /* F1 D3 IRET, four bytes a vector */
#define PM_EXC      0x3400              /* F1 DD, four bytes an exception  */

#define T_ENTRY 0xD0
#define T_RET   0xD1
#define T_CB    0xD2
#define T_VEC   0xD3
#define T_IRQRET 0xD4
#define T_EXCRET 0xD5
#define T_RAWPM 0xD6
#define T_RAWRM 0xD7
#define T_CBRET 0xDB
#define T_XMS   0xDC
#define T_EXC   0xDD
#define T_VENDOR 0xDE
#define T_EMS   0xD8

#define FL_ARITH 0x08D5u                /* CF PF AF ZF SF OF               */

static struct x86 *g_c;
static const struct dpmih_dos *g_dos;
static int      g_on;                   /* a client is running            */
static int      g_c32;                  /* and it is a 32-bit one         */
static uint16_t g_hostseg;              /* its gift of host data          */
static uint16_t g_hcs, g_hss, g_cbsel;
static uint32_t g_hss_base, g_hsp;
static uint32_t g_switches, g_calls, g_reflects;

/*
 * The descriptor table: 0 free, 1 the client's, 2 the host's. It is in
 * the machine's own memory, because the MS-DOS extensions hand a client
 * an alias of it - Borland's RTM asks - and a client may then write a
 * descriptor there directly, as it could into Windows' LDT.
 */
static uint8_t  (*g_desc)[8];
static uint32_t g_ldt;                  /* its linear address             */
static uint8_t  g_dused[NDESC];
static uint16_t g_ldtsel;               /* the alias                      */
static uint16_t g_pspsel;               /* the client's PSP               */
static uint16_t g_psp_seg;
static uint16_t g_dta_sel;              /* its DTA as it set it            */
static uint32_t g_dta_off;

/* Extended memory: DPMI's blocks and XMS's, one pool. */
static struct blk { uint32_t at, size; uint8_t used, xms, locks; } g_blk[NBLK];

/* 0002h's segments, which are never freed. */
static struct { uint16_t seg, sel; } g_segs[NSEG];
static int g_nsegs;

/* 0100h's blocks. */
static struct { uint16_t seg, sel, n; } g_dosb[NDOS];

static uint16_t g_pv_sel[256];
static uint32_t g_pv_off[256];
static uint8_t  g_pv_hooked[256];
static uint16_t g_ex_sel[32];
static uint32_t g_ex_off[32];
static uint8_t  g_ex_set[32];

static struct { int used; uint16_t sel; uint32_t off; uint16_t ssel; uint32_t soff; uint32_t lin; } g_cb[NCB];

/* What a switch to the other mode will come back to. */
enum { K_REFLECT = 1, K_CALLRM, K_RMIRQ, K_RMCB };
static struct save {
    int      kind;
    uint32_t r[8];
    uint16_t sr[6];
    uint32_t base[6];
    uint8_t  big[6];
    uint32_t ip, fl, ipmask, spmask;
    int      pm;
    uint32_t aux;                       /* a structure's linear address    */
    uint32_t hsp;                       /* the host stack before it        */
    uint8_t  off32;                     /* a 32-bit client's bases went    */
} g_save[DEPTH];
static int g_depth;

int dpmih_active(void) { return g_on; }

/*
 * **A 32-BIT CLIENT'S OFFSETS ARE 32 BITS**, as the MS-DOS extensions gave
 * one: DS:EDX rather than DS:DX. True only for the call reflect_as made
 * itself with the client's bases - the frame the vector stub sees is the
 * host's return - so a real-mode handler that calls DOS while the client
 * waits, and DJGPP's calls through 0300h with real-mode segments, still
 * have sixteen-bit offsets.
 */
int dpmih_dos_off32(uint16_t cs, uint16_t ip)
{
    const struct save *s;
    if (!g_on || g_depth <= 0) return 0;
    s = &g_save[g_depth - 1];
    return s->kind == K_REFLECT && s->off32 && cs == ROM_SEG && ip == RM_RET;
}

/* ------------------------------------------------------------------ */
/* Small things                                                       */
/* ------------------------------------------------------------------ */

static uint16_t W(int i) { return (uint16_t)g_c->r[i]; }
static void     SW(int i, uint32_t v) { g_c->r[i] = (g_c->r[i] & 0xFFFF0000u) | (v & 0xFFFF); }
static uint8_t  BL(void) { return (uint8_t)g_c->r[X86_BX]; }
static uint8_t  AH(void) { return (uint8_t)(g_c->r[X86_AX] >> 8); }
static uint8_t  AL(void) { return (uint8_t)g_c->r[X86_AX]; }
/* (E)DX and its relatives: what a 32-bit client passes is 32 bits. */
static uint32_t EX(int i) { return g_c32 ? g_c->r[i] : (g_c->r[i] & 0xFFFF); }
static void     SEX(int i, uint32_t v) { if (g_c32) g_c->r[i] = v; else SW(i, v); }

static void cf(int on) { if (on) g_c->fl |= X86_CF; else g_c->fl &= ~X86_CF; }
static void fail(uint16_t code) { SW(X86_AX, code); cf(1); }

static uint8_t  rb(uint32_t a) { return x86_rd8(g_c, a); }
static uint16_t rw(uint32_t a) { return x86_rd16(g_c, a); }
static uint32_t rd(uint32_t a) { return (uint32_t)rw(a) | (uint32_t)rw(a + 2) << 16; }
static void     wb(uint32_t a, uint8_t v) { x86_wr8(g_c, a, v); }
static void     ww(uint32_t a, uint16_t v) { x86_wr16(g_c, a, v); }
static void     wd(uint32_t a, uint32_t v) { ww(a, (uint16_t)v); ww(a + 2, (uint16_t)(v >> 16)); }

static void rom(uint32_t off, const uint8_t *b, int n)
{
    int i;
    for (i = 0; i < n; i++) g_c->mem[ROM + off + (uint32_t)i] = b[i];
}

static void say(int key, const char *what, uint32_t a, uint32_t b)
{
    if (g_dos && g_dos->refuse) g_dos->refuse(key, what, a, b);
}

static void stop(const char *why, uint32_t a)
{
    kprintf("dpmih: %s 0x%x - the program is ended\n", why, a);
    g_dos->terminate(0xFF);
}

/* ------------------------------------------------------------------ */
/* Descriptors                                                        */
/* ------------------------------------------------------------------ */

static uint16_t SEL(int i) { return (uint16_t)(i << 3 | 7); }

static int idx_of(uint16_t sel)
{
    int i = sel >> 3;
    if (!(sel & 4) || i <= 0 || i >= NDESC || !g_dused[i]) return -1;
    return i;
}

static uint32_t d_base(const uint8_t *d)
{
    return (uint32_t)d[2] | (uint32_t)d[3] << 8 | (uint32_t)d[4] << 16 | (uint32_t)d[7] << 24;
}

static uint32_t d_limit(const uint8_t *d)
{
    uint32_t l = (uint32_t)d[0] | (uint32_t)d[1] << 8 | (uint32_t)(d[6] & 0x0F) << 16;
    return (d[6] & 0x80) ? (l << 12 | 0xFFF) : l;
}

static void d_set_base(uint8_t *d, uint32_t b)
{
    d[2] = (uint8_t)b; d[3] = (uint8_t)(b >> 8); d[4] = (uint8_t)(b >> 16); d[7] = (uint8_t)(b >> 24);
}

static void d_set_limit(uint8_t *d, uint32_t l)
{
    if (l > 0xFFFFF) { d[6] |= 0x80; l >>= 12; } else d[6] &= 0x7F;
    d[0] = (uint8_t)l; d[1] = (uint8_t)(l >> 8);
    d[6] = (uint8_t)((d[6] & 0xF0) | ((l >> 16) & 0x0F));
}

static void d_make(int i, uint32_t base, uint32_t limit, uint8_t acc, int big)
{
    uint8_t *d = g_desc[i];
    int k;
    for (k = 0; k < 8; k++) d[k] = 0;
    d[5] = acc;
    d[6] = big ? 0x40 : 0;
    d_set_base(d, base);
    d_set_limit(d, limit);
}

static int desc_cb(void *ctx, uint16_t sel, uint32_t *base, uint32_t *limit,
                   int *big, uint8_t *acc)
{
    int i = sel >> 3;
    const uint8_t *d;
    (void)ctx;
    if (!(sel & 4) || i <= 0 || i >= NDESC || !g_desc) return -1;
    d = g_desc[i];
    if (!(d[5] & 0x10)) return -1;                     /* code or data */
    if (!(d[5] & 0x80)) return 1;                      /* not present */
    *base = d_base(d);
    *limit = d_limit(d);
    *big = (d[6] & 0x40) != 0;
    *acc = d[5];
    return 0;
}

/* n consecutive free descriptors, the first index, or -1. */
static int d_alloc(int n, int owner)
{
    int i, k;
    for (i = 16; i + n <= NDESC; i++) {
        for (k = 0; k < n && !g_dused[i + k]; k++) ;
        if (k == n) {
            for (k = 0; k < n; k++) {
                g_dused[i + k] = (uint8_t)owner;
                d_make(i + k, 0, 0, 0xF2, 0);
            }
            return i;
        }
        i += k;
    }
    return -1;
}

static uint16_t new_desc(uint32_t base, uint32_t limit, int code, int big, int owner)
{
    int i = d_alloc(1, owner);
    if (i < 0) return 0;
    d_make(i, base, limit, code ? 0xFA : 0xF2, big);
    return SEL(i);
}

/* 0002h: one data selector per segment, for good. */
static uint16_t seg_sel(uint16_t seg)
{
    int i;
    uint16_t s;
    for (i = 0; i < g_nsegs; i++) if (g_segs[i].seg == seg) return g_segs[i].sel;
    s = new_desc((uint32_t)seg << 4, 0xFFFF, 0, 0, 2);
    if (s && g_nsegs < NSEG) { g_segs[g_nsegs].seg = seg; g_segs[g_nsegs].sel = s; g_nsegs++; }
    return s;
}

/* ------------------------------------------------------------------ */
/* Extended memory                                                    */
/* ------------------------------------------------------------------ */

static uint32_t memtop(void) { return g_c->memsz > XMEM_LO ? g_c->memsz : XMEM_LO; }

/* The lowest address with n free bytes at it, or 0. */
static uint32_t gap_at(uint32_t n, int skip)
{
    uint32_t best = 0;
    int i, j;
    for (i = -1; i < NBLK; i++) {
        uint32_t a;
        int clash = 0;
        if (i >= 0 && (!g_blk[i].used || i == skip)) continue;
        a = i < 0 ? XMEM_LO : g_blk[i].at + g_blk[i].size;
        if (a + n > memtop() || a + n < a) continue;
        for (j = 0; j < NBLK; j++)
            if (g_blk[j].used && j != skip && a < g_blk[j].at + g_blk[j].size
                && g_blk[j].at < a + n) { clash = 1; break; }
        if (!clash && (!best || a < best)) best = a;
    }
    return best;
}

static uint32_t largest_free(uint32_t *total)
{
    uint32_t big = 0, sum = 0;
    int i, j;
    for (i = -1; i < NBLK; i++) {
        uint32_t a, next = memtop();
        if (i >= 0 && !g_blk[i].used) continue;
        a = i < 0 ? XMEM_LO : g_blk[i].at + g_blk[i].size;
        for (j = 0; j < NBLK; j++)
            if (g_blk[j].used && g_blk[j].at >= a && g_blk[j].at < next) next = g_blk[j].at;
        if (next > a) {
            /* a used block overlapping a is not possible: blocks do not
               overlap, so this gap is all free */
            sum += next - a;
            if (next - a > big) big = next - a;
        }
    }
    if (total) *total = sum;
    return big;
}

static void zero(uint32_t a, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n && a + i < g_c->memsz; i++) g_c->mem[a + i] = 0;
}

/* A block of n bytes: its index, or -1. */
static int blk_alloc(uint32_t n, int xms)
{
    uint32_t a;
    int i;
    if (!n) n = 1;
    n = (n + 4095) & ~4095u;
    a = gap_at(n, -1);
    if (!a) return -1;
    for (i = 0; i < NBLK; i++)
        if (!g_blk[i].used) {
            g_blk[i].at = a; g_blk[i].size = n; g_blk[i].used = 1;
            g_blk[i].xms = (uint8_t)xms; g_blk[i].locks = 0;
            zero(a, n);
            return i;
        }
    return -1;
}

/* Grow or shrink, in place where it can and moved where it cannot. */
static int blk_resize(int i, uint32_t n)
{
    uint32_t a, k;
    if (!n) n = 1;
    n = (n + 4095) & ~4095u;
    if (n <= g_blk[i].size) { g_blk[i].size = n; return 0; }
    {
        int j, clash = 0;
        uint32_t s = g_blk[i].at;
        if (s + n <= memtop())
            for (j = 0; j < NBLK; j++)
                if (j != i && g_blk[j].used && s < g_blk[j].at + g_blk[j].size
                    && g_blk[j].at < s + n) { clash = 1; break; }
        if (s + n <= memtop() && !clash) {
            zero(s + g_blk[i].size, n - g_blk[i].size);
            g_blk[i].size = n;
            return 0;
        }
    }
    a = gap_at(n, i);
    if (!a) return -1;
    for (k = 0; k < g_blk[i].size; k++) g_c->mem[a + k] = g_c->mem[g_blk[i].at + k];
    zero(a + g_blk[i].size, n - g_blk[i].size);
    g_blk[i].at = a;
    g_blk[i].size = n;
    return 0;
}

/*
 * **EXTENDED MEMORY LENT TO A NATIVE CHILD (18.18)**, as a DOS extender
 * under DOS took its memory from XMS: the largest free stretch, marked
 * used until it comes back, so that XMS and the host's own blocks keep
 * out of it meanwhile.
 */
int dpmih_ext_lend(uint32_t *at, uint32_t *size)
{
    uint32_t n;
    int i;

    if (!g_c) return 0;
    n = largest_free(0) & ~4095u;
    if (n < 0x400000u) return 0;
    i = blk_alloc(n, 0);
    if (i < 0) return 0;
    g_blk[i].locks = 1;
    *at = g_blk[i].at;
    *size = g_blk[i].size;
    return i + 1;
}

void dpmih_ext_return(int h)
{
    if (h > 0 && h <= NBLK) g_blk[h - 1].used = 0;
}

static int blk_of(uint32_t handle, int xms)
{
    int i = (int)handle - 1;
    if (i < 0 || i >= NBLK || !g_blk[i].used || g_blk[i].xms != xms) return -1;
    return i;
}

/* ------------------------------------------------------------------ */
/* Switching modes                                                    */
/* ------------------------------------------------------------------ */

static struct save *push_save(int kind)
{
    struct save *s;
    int i;
    if (g_depth >= DEPTH) { stop("mode switches nested too deep, at depth", g_depth); return 0; }
    s = &g_save[g_depth++];
    s->kind = kind;
    for (i = 0; i < 8; i++) s->r[i] = g_c->r[i];
    for (i = 0; i < 6; i++) { s->sr[i] = g_c->sr[i]; s->base[i] = g_c->base[i]; s->big[i] = g_c->big[i]; }
    s->ip = g_c->ip; s->fl = g_c->fl; s->ipmask = g_c->ipmask; s->spmask = g_c->spmask;
    s->pm = g_c->pm;
    s->aux = 0;
    s->hsp = g_hsp;
    return s;
}

/*
 * **A RETURN FROM THE HOST RELOADS THE SEGMENT REGISTERS.** A host's
 * handler saved them on the way in and popped them on the way out, and a
 * pop is a load - so a descriptor the client changed through INT 31h is
 * in the register the moment the call returns. Borland's RTM counts on
 * it: it puts a new selector in ES, sets its base with 0007h and goes on
 * using ES. A register whose selector has gone is nulled, as the pop
 * would have faulted and the host would have cleared it.
 */
static void reload_segs(void)
{
    static const int order[6] = { X86_CS, X86_SS, X86_DS, X86_ES, X86_FS, X86_GS };
    int k;
    if (!g_c->pm) return;
    for (k = 0; k < 6; k++) {
        int s = order[k];
        if (x86_set_seg(g_c, s, g_c->sr[s]) != 0 && s != X86_CS && s != X86_SS)
            x86_set_seg(g_c, s, 0);
    }
}

/* Put back what a save holds, and in protected mode load its selectors
   again rather than trust the caches - see reload_segs. */
static void restore(const struct save *s)
{
    int i;
    for (i = 0; i < 8; i++) g_c->r[i] = s->r[i];
    for (i = 0; i < 6; i++) { g_c->sr[i] = s->sr[i]; g_c->base[i] = s->base[i]; g_c->big[i] = s->big[i]; }
    g_c->ip = s->ip; g_c->fl = s->fl; g_c->ipmask = s->ipmask; g_c->spmask = s->spmask;
    g_c->pm = s->pm;
    g_hsp = s->hsp;
    reload_segs();
}

static void to_rm(void)
{
    g_c->pm = 0;
    g_switches++;
}

static void to_pm(void)
{
    g_c->pm = 1;
    g_switches++;
}

/* A real-mode segment load, or a protected-mode one that must not fail. */
static int seg(int s, uint16_t v)
{
    if (x86_set_seg(g_c, s, v) == 0) return 0;
    stop("a selector that is not there, in a mode switch:", v);
    return -1;
}

/* The real-mode stack a level of switching uses, in the host's data. */
static uint32_t rm_stack_top(void) { return (uint32_t)g_depth * RMSTACK; }

/* The host's protected-mode stack, a level at a time. */
static void host_stack(void)
{
    if (g_hsp < HOSTLVL) { stop("the host's stack ran out at", g_hsp); return; }
    seg(X86_SS, g_hss);
    g_c->r[X86_SP] = g_hsp;
    g_hsp -= HOSTLVL;
}

static void pm_push(uint32_t v)
{
    if (g_c32) x86_push32(g_c, v); else x86_push16(g_c, (uint16_t)v);
}

static uint32_t pm_pop(void)
{
    return g_c32 ? x86_pop32(g_c) : x86_pop16(g_c);
}

static void pm_frame(uint32_t fl, uint16_t cs, uint32_t ip)
{
    pm_push(fl);
    pm_push(cs);
    pm_push(ip);
}

static void pm_jump(uint16_t sel, uint32_t off)
{
    if (seg(X86_CS, sel) == 0) g_c->ip = off & g_c->ipmask;
}

/* ------------------------------------------------------------------ */
/* Interrupts in protected mode                                       */
/* ------------------------------------------------------------------ */

static void int31(void);

static void exception_as(int v, uint32_t err, int handler)
{
    if (handler && v < 32 && g_ex_set[v]) {
        uint16_t ss = g_c->sr[X86_SS], cs = g_c->sr[X86_CS];
        uint32_t sp = g_c->r[X86_SP] & g_c->spmask, fl = g_c->fl, ip = g_c->ip;
        host_stack();
        pm_push(ss); pm_push(sp); pm_push(fl); pm_push(cs); pm_push(ip);
        pm_push(err);
        pm_push(g_hcs); pm_push(PM_EXCRET);
        g_c->fl &= ~(X86_IF | X86_TF);
        pm_jump(g_ex_sel[v], g_ex_off[v]);
        return;
    }
    if (v <= 7) {                           /* DPMI 0.9: as an interrupt */
        pm_frame(g_c->fl, g_c->sr[X86_CS], g_c->ip);
        g_c->fl &= ~(X86_IF | X86_TF);
        pm_jump(g_pv_sel[v], g_pv_off[v]);
        return;
    }
    kprintf("dpmih: exception %d, code %x, at %04x:%08x\n", v, err,
            (uint32_t)g_c->sr[X86_CS], g_c->ip);
    stop("an exception nothing handles:", (uint32_t)v);
}

static void exception(int v, uint32_t err) { exception_as(v, err, 1); }

/* A device interrupt in real mode for a protected-mode handler: on the
   host's stack, returning to a stub that goes back. */
static void rm_irq_to_pm(int v)
{
    struct save *s = push_save(K_RMIRQ);
    if (!s) return;
    to_pm();
    x86_set_seg(g_c, X86_DS, 0);
    x86_set_seg(g_c, X86_ES, 0);
    x86_set_seg(g_c, X86_FS, 0);
    x86_set_seg(g_c, X86_GS, 0);
    host_stack();
    pm_frame(s->fl, g_hcs, PM_IRQRET);
    g_c->fl &= ~(X86_IF | X86_TF);
    pm_jump(g_pv_sel[v], g_pv_off[v]);
}

static void pmint(void *ctx, struct x86 *c, int v, int kind, uint32_t err)
{
    (void)ctx;
    (void)c;
    if (!g_c->pm) {                         /* routed from real mode */
        if (g_on && g_pv_hooked[v & 0xFF]) rm_irq_to_pm(v & 0xFF);
        else x86_interrupt(g_c, (uint8_t)v);
        return;
    }
    if (kind == X86_FAULT) { exception(v, err); return; }
    if (kind == X86_SOFT && v == 0x31 && !g_pv_hooked[0x31]) { int31(); return; }
    pm_frame(g_c->fl, g_c->sr[X86_CS], g_c->ip);
    g_c->fl &= ~(X86_IF | X86_TF);
    pm_jump(g_pv_sel[v & 0xFF], g_pv_off[v & 0xFF]);
}

/* Reflect vector v to real mode, with the general registers as they are
   and the segment registers the host's, as a host did. */
static void reflect_as(int v, int dos)
{
    struct save *s;
    uint16_t vs = rw((uint32_t)v * 4 + 2);

    /*
     * **THE FRAME STAYS ON THE CLIENT'S STACK WHILE REAL MODE RUNS**, as
     * a host left it: vec_stub took it off to look at the call, and it is
     * put back here with the host waiting at the stub's IRET. Borland's
     * RTM is why: its resident real-mode handler switches back into
     * protected mode by itself and IRETs from the client's stack, and with
     * the frame gone it found the stack six bytes off.
     */
    pm_frame(g_c->fl, g_c->sr[X86_CS], g_c->ip);
    g_c->fl &= ~(X86_IF | X86_TF);
    if (seg(X86_CS, g_hcs) != 0) return;
    g_c->ip = PM_VEC + (uint32_t)v * 4 + 2;
    s = push_save(K_REFLECT);
    if (!s) return;
    s->aux = (uint32_t)dos;
    s->off32 = 0;
    to_rm();
    seg(X86_DS, g_hostseg);
    seg(X86_ES, g_hostseg);
    /*
     * **THE TRANSLATION IS THE ADDRESS SPACE.** A host with the MS-DOS
     * extensions copied a protected-mode caller's buffers down below a
     * megabyte and back. Here DOS and the BIOS are dosrm.c's, and every
     * one of them reads DS:DX as base plus offset - so when the vector
     * still goes straight to them, the protected-mode bases go with the
     * call and the buffer is read where it is, past a megabyte or not.
     * A real-mode program's own handler gets the host's segments, as
     * reflection always gave it.
     */
    if (dos && (vs == ROM_SEG || vs == 0x0070)) {
        g_c->base[X86_DS] = s->base[X86_DS];
        g_c->base[X86_ES] = s->base[X86_ES];
        s->off32 = (uint8_t)g_c32;
    }
    seg(X86_FS, 0);
    seg(X86_GS, 0);
    seg(X86_SS, g_hostseg);
    g_c->r[X86_SP] = rm_stack_top() - 2;
    seg(X86_CS, ROM_SEG);
    g_c->ip = RM_RET;
    g_reflects++;
    x86_interrupt(g_c, (uint8_t)v);
}


/*
 * **THE MS-DOS EXTENSIONS**, which Windows' DPMI host had and Borland's
 * RTM will not start without: INT 2Fh 168Ah with "MS-DOS" answers an
 * entry point, and INT 21h from protected mode takes selectors. Most of
 * INT 21h needs nothing more than reflect_as's bases; these are the calls
 * that hand back a segment or are about protected mode's own things -
 * vectors, memory, the PSP and the DTA - and are answered here.
 */
static void vendor_query(void)
{
    static const char want[] = "MS-DOS";
    uint32_t a = g_c->base[X86_DS] + EX(X86_SI);
    int k;
    for (k = 0; want[k]; k++) if (rb(a + (uint32_t)k) != (uint8_t)want[k]) break;
    if (want[k] || rb(a + (uint32_t)k)) { say(15, "INT 2Fh 168Ah for a vendor not here", rb(a), 0); return; }
    g_c->r[X86_AX] &= ~0xFFu;
    x86_set_seg(g_c, X86_ES, g_hcs);
    SEX(X86_DI, PM_VENDOR);
}

/* The extensions' entry: 0100h is the LDT's alias. */
static void vendor_call(void)
{
    if (W(X86_AX) == 0x0100) { SW(X86_AX, g_ldtsel); cf(0); return; }
    say(15, "MS-DOS extensions function not answered, AX", W(X86_AX), 0);
    cf(1);
}

/* 48h's blocks: memory past a megabyte behind a run of selectors. */
static int dos_block_sels(int b, uint16_t first, int n)
{
    int k;
    uint32_t bytes = g_blk[b].size;
    for (k = 0; k < n; k++) {
        uint32_t left = bytes - (uint32_t)k * 0x10000;
        d_make((first >> 3) + k, g_blk[b].at + (uint32_t)k * 0x10000,
               k == 0 ? bytes - 1 : (left > 0x10000 ? 0xFFFF : left - 1), 0xF2, 0);
    }
    return 0;
}

static struct { uint16_t sel, n; int b; } g_pmem[64];

static void pm_int21(void)
{
    uint8_t ah = AH();
    int k;

    switch (ah) {
    case 0x25:                              /* a protected-mode vector */
        g_pv_sel[AL()] = g_c->sr[X86_DS];
        g_pv_off[AL()] = EX(X86_DX);
        g_pv_hooked[AL()] = !(g_c->sr[X86_DS] == g_hcs && EX(X86_DX) == PM_VEC + (uint32_t)AL() * 4);
        return;
    case 0x35:
        x86_set_seg(g_c, X86_ES, g_pv_sel[AL()]);
        SEX(X86_BX, g_pv_off[AL()]);
        return;
    case 0x1A:                              /* the DTA, as it was given */
        g_dta_sel = g_c->sr[X86_DS];
        g_dta_off = EX(X86_DX);
        reflect_as(0x21, 1);
        return;
    case 0x2F:
        if (g_dta_sel) {
            x86_set_seg(g_c, X86_ES, g_dta_sel);
            SEX(X86_BX, g_dta_off);
            return;
        }
        reflect_as(0x21, 2);
        return;
    case 0x34: case 0x52:                   /* a segment comes back in ES */
        reflect_as(0x21, 2);
        return;
    case 0x5D:                              /* 5D06h: and in DS */
        reflect_as(0x21, AL() == 0x06 ? 3 : 1);
        return;
    case 0x51: case 0x62: {                 /* the CURRENT PSP's selector */
        uint16_t cur = g_dos->psp();
        SW(X86_BX, cur == g_psp_seg ? g_pspsel : seg_sel(cur));
        return;
    }
    case 0x50: {                            /* a PSP, by its selector */
        int i = idx_of(W(X86_BX));
        if (i >= 0) SW(X86_BX, d_base(g_desc[i]) >> 4);
        reflect_as(0x21, 1);
        return;
    }
    case 0x48: {
        uint32_t paras = W(X86_BX), n = (paras * 16 + 0xFFFF) >> 16, total;
        int b, d, slot;
        if (!n) n = 1;
        for (slot = 0; slot < 64 && g_pmem[slot].sel; slot++) ;
        b = slot < 64 ? blk_alloc(paras ? paras * 16 : 16, 0) : -1;
        if (b < 0) {
            uint32_t big = largest_free(&total);
            SW(X86_BX, big / 16 > 0xFFFF ? 0xFFFF : big / 16);
            SW(X86_AX, 8);
            cf(1);
            return;
        }
        g_blk[b].xms = 3;                   /* DOS's, through a selector */
        d = d_alloc((int)n, 1);
        if (d < 0) { g_blk[b].used = 0; SW(X86_AX, 8); SW(X86_BX, 0); cf(1); return; }
        dos_block_sels(b, SEL(d), (int)n);
        g_pmem[slot].sel = SEL(d);
        g_pmem[slot].n = (uint16_t)n;
        g_pmem[slot].b = b;
        SW(X86_AX, SEL(d));
        cf(0);
        return;
    }
    case 0x49: case 0x4A:
        for (k = 0; k < 64; k++) if (g_pmem[k].sel && g_pmem[k].sel == g_c->sr[X86_ES]) break;
        if (k == 64) {                          /* a real DOS block's selector */
            if (ah == 0x4A || ah == 0x49) {
                uint32_t base = g_c->base[X86_ES];
                if (base < 0xA0000 && !(base & 15)) {
                    uint16_t rseg = (uint16_t)(base >> 4), largest = 0;
                    int r = ah == 0x49 ? g_dos->free(rseg) : g_dos->resize(rseg, W(X86_BX), &largest);
                    if (r) { if (r == 8) SW(X86_BX, largest); SW(X86_AX, (uint32_t)r); cf(1); }
                    else cf(0);
                    return;
                }
            }
            SW(X86_AX, 9);
            cf(1);
            return;
        }
        if (ah == 0x49) {
            int j;
            g_blk[g_pmem[k].b].used = 0;
            for (j = 0; j < g_pmem[k].n; j++) g_dused[(g_pmem[k].sel >> 3) + j] = 0;
            g_pmem[k].sel = 0;
            x86_set_seg(g_c, X86_ES, 0);
            cf(0);
            return;
        }
        {
            uint32_t paras = W(X86_BX), n = (paras * 16 + 0xFFFF) >> 16;
            if (!n) n = 1;
            if (n > g_pmem[k].n || blk_resize(g_pmem[k].b, paras ? paras * 16 : 16) != 0) {
                uint32_t total, big = largest_free(&total);
                SW(X86_BX, big / 16 > 0xFFFF ? 0xFFFF : big / 16);
                SW(X86_AX, 8);
                cf(1);
                return;
            }
            dos_block_sels(g_pmem[k].b, g_pmem[k].sel, g_pmem[k].n);
            x86_set_seg(g_c, X86_ES, g_pmem[k].sel);
            cf(0);
            return;
        }
    }
    reflect_as(0x21, 1);
}

/* The default handler: pop the frame the INT pushed - or the PUSHF and
   CALL FAR a client chains with - and do the host's work as though at
   the caller's instruction, so what real mode answers in the flags
   reaches the caller rather than an IRET that would throw it away. */
static void vec_stub(void)
{
    int v = (int)((g_c->ip - 2 - PM_VEC) / 4);
    uint32_t ip = pm_pop(), cs = pm_pop(), fl = pm_pop();

    if (seg(X86_CS, (uint16_t)cs) != 0) return;
    g_c->ip = ip & g_c->ipmask;
    g_c->fl = (fl & 0x7FD5u) | 2;
    if (v == 0x31) { int31(); return; }
    if (v == 0x21) { pm_int21(); return; }
    if (v == 0x2F && W(X86_AX) == 0x1686) { SW(X86_AX, 0); return; }
    if (v == 0x2F && W(X86_AX) == 0x168A) { vendor_query(); return; }
    reflect_as(v, v == 0x10 || v == 0x33);
}

/* What real mode did comes back. */
static void rm_done(void)
{
    struct save *s;
    uint32_t res[8], fl;
    int i;

    if (!g_depth) { stop("a real-mode return with nothing to return to, at", g_c->ip); return; }
    s = &g_save[--g_depth];
    for (i = 0; i < 8; i++) res[i] = g_c->r[i];
    fl = g_c->fl;
    if (s->kind == K_CALLRM) {
        uint32_t a = s->aux;
        static const int order[8] = { X86_DI, X86_SI, X86_BP, -1, X86_BX, X86_DX, X86_CX, X86_AX };
        for (i = 0; i < 8; i++) if (order[i] >= 0) wd(a + (uint32_t)i * 4, res[order[i]]);
        ww(a + 0x20, (uint16_t)fl);
        ww(a + 0x22, g_c->sr[X86_ES]);
        ww(a + 0x24, g_c->sr[X86_DS]);
        ww(a + 0x26, g_c->sr[X86_FS]);
        ww(a + 0x28, g_c->sr[X86_GS]);
        restore(s);
        cf(0);
        return;
    }
    if (s->kind == K_REFLECT) {
        uint16_t res_es = g_c->sr[X86_ES], res_ds = g_c->sr[X86_DS];
        restore(s);
        for (i = 0; i < 8; i++) if (i != X86_SP) g_c->r[i] = res[i];
        if (s->aux == 2) x86_set_seg(g_c, X86_ES, seg_sel(res_es));
        if (s->aux == 3) x86_set_seg(g_c, X86_DS, seg_sel(res_ds));
        {                               /* what real mode said, into the frame */
            uint32_t fa = g_c->base[X86_SS]
                        + ((g_c->r[X86_SP] + (g_c32 ? 8u : 4u)) & g_c->spmask);
            uint16_t ff = rw(fa);
            ww(fa, (uint16_t)((ff & ~(FL_ARITH | X86_DF)) | (fl & (FL_ARITH | X86_DF))));
        }
        return;
    }
    stop("a real-mode return to the wrong kind of switch:", (uint32_t)s->kind);
}

/* ------------------------------------------------------------------ */
/* The mode switch, and its raw form                                  */
/* ------------------------------------------------------------------ */

static void entry(void)
{
    uint16_t rip, rcs, rds = g_c->sr[X86_DS], rss = g_c->sr[X86_SS], env;
    uint16_t cs, ds, ss, es, psp = g_dos->psp();
    int i;

    rip = x86_pop16(g_c);
    rcs = x86_pop16(g_c);
    x86_set_seg(g_c, X86_CS, rcs);
    g_c->ip = rip;
    if (g_on) { SW(X86_AX, 0x8011); g_c->fl |= X86_CF; return; }

    g_c32 = W(X86_AX) & 1;
    g_hostseg = g_c->sr[X86_ES];
    g_depth = 0;
    {
        int b = blk_alloc(NDESC * 8, 0);
        if (b < 0) { SW(X86_AX, 0x8012); g_c->fl |= X86_CF; return; }
        g_blk[b].xms = 2;
        g_ldt = g_blk[b].at;
        g_desc = (uint8_t (*)[8])(g_c->mem + g_ldt);
        for (i = 0; i < NDESC; i++) g_dused[i] = 0;
    }
    g_hcs = new_desc(ROM, 0xFFFF, 1, g_c32, 2);
    g_ldtsel = new_desc(g_ldt, NDESC * 8 - 1, 0, 0, 2);
    {
        int b = blk_alloc(HOSTSTK, 0);
        if (b < 0) { SW(X86_AX, 0x8012); g_c->fl |= X86_CF; return; }
        g_blk[b].xms = 2;                   /* the host's: no handle reaches it */
        g_hss_base = g_blk[b].at;
        g_hss = new_desc(g_hss_base, HOSTSTK - 1, 0, g_c32, 2);
        g_hsp = HOSTSTK;
    }
    g_cbsel = new_desc(0, 0xFFFF, 0, 0, 2);
    cs = new_desc((uint32_t)rcs << 4, 0xFFFF, 1, 0, 1);
    /* the client's own, which it may change - unlike 0002h's */
    ds = new_desc((uint32_t)rds << 4, 0xFFFF, 0, 0, 1);
    ss = rss == rds ? ds : new_desc((uint32_t)rss << 4, 0xFFFF, 0, 0, 1);
    es = new_desc((uint32_t)psp << 4, 0xFF, 0, 0, 1);
    /* The environment becomes a selector, as hosts did. */
    env = rw(((uint32_t)psp << 4) + 0x2C);
    if (env) {
        uint32_t paras = rw(((uint32_t)(env - 1) << 4) + 3);
        uint16_t es2 = new_desc((uint32_t)env << 4, paras ? paras * 16 - 1 : 0x7FFF, 0, 0, 1);
        if (es2) ww(((uint32_t)psp << 4) + 0x2C, es2);
    }
    g_pspsel = es;
    g_psp_seg = psp;
    g_dta_sel = 0;
    if (!g_hcs || !g_hss || !g_cbsel || !cs || !ds || !ss || !es) {
        SW(X86_AX, 0x8011);
        g_c->fl |= X86_CF;
        return;
    }
    for (i = 0; i < 256; i++) {
        g_pv_sel[i] = g_hcs;
        g_pv_off[i] = PM_VEC + (uint32_t)i * 4;
        g_pv_hooked[i] = 0;
    }
    for (i = 0; i < 32; i++) g_ex_set[i] = 0;

    g_on = 1;
    g_c->rmroute = 1;
    g_c->amask = 0xFFFFFFFFu;
    to_pm();
    seg(X86_CS, cs);
    g_c->ip = rip;
    seg(X86_DS, ds);
    seg(X86_SS, ss);
    seg(X86_ES, es);
    seg(X86_FS, 0);
    seg(X86_GS, 0);
    g_c->r[X86_SP] &= 0xFFFF;
    g_c->fl &= ~X86_CF;
    kprintf("dpmih: a %d-bit client entered protected mode, CS %04x DS %04x "
            "SS %04x ES %04x, host data at %04x\n", g_c32 ? 32 : 16,
            (uint32_t)cs, (uint32_t)ds, (uint32_t)ss, (uint32_t)es, (uint32_t)g_hostseg);
}

static void raw_to_rm(void)
{
    uint16_t ds = W(X86_AX), es = W(X86_CX), ss = W(X86_DX), cs = W(X86_SI);
    uint32_t sp = EX(X86_BX), ip = EX(X86_DI);
    to_rm();
    seg(X86_DS, ds); seg(X86_ES, es); seg(X86_SS, ss);
    seg(X86_FS, 0); seg(X86_GS, 0);
    seg(X86_CS, cs);
    g_c->r[X86_SP] = sp & 0xFFFF;
    g_c->ip = ip & 0xFFFF;
}

static void raw_to_pm(void)
{
    uint16_t ds = W(X86_AX), es = W(X86_CX), ss = W(X86_DX), cs = W(X86_SI);
    uint32_t sp = g_c->r[X86_BX], ip = g_c->r[X86_DI];
    to_pm();
    if (seg(X86_DS, ds) || seg(X86_ES, es) || seg(X86_SS, ss) || seg(X86_CS, cs)) return;
    seg(X86_FS, 0); seg(X86_GS, 0);
    g_c->r[X86_SP] = sp & g_c->spmask;
    g_c->ip = ip & g_c->ipmask;
}

/* ------------------------------------------------------------------ */
/* Real-mode calls and callbacks                                      */
/* ------------------------------------------------------------------ */

static void call_rm(int how)
{
    uint32_t a = g_c->base[X86_ES] + EX(X86_DI);
    uint32_t src = g_c->base[X86_SS] + (g_c->r[X86_SP] & g_c->spmask);
    uint16_t words = W(X86_CX), ss, sp, i;
    uint8_t v = BL();
    struct save *s;
    static const int order[8] = { X86_DI, X86_SI, X86_BP, -1, X86_BX, X86_DX, X86_CX, X86_AX };
    uint16_t tmp[64];

    if (words > 64) words = 64;
    for (i = 0; i < words; i++) tmp[i] = rw(src + (uint32_t)i * 2);
    s = push_save(K_CALLRM);
    if (!s) return;
    s->aux = a;
    g_calls++;
    to_rm();
    for (i = 0; i < 8; i++) if (order[i] >= 0) g_c->r[order[i]] = rd(a + (uint32_t)i * 4);
    g_c->fl = (g_c->fl & 0xFFFF0000u) | (rw(a + 0x20) & 0x7FD5u) | 2;
    seg(X86_ES, rw(a + 0x22));
    seg(X86_DS, rw(a + 0x24));
    seg(X86_FS, rw(a + 0x26));
    seg(X86_GS, rw(a + 0x28));
    ss = rw(a + 0x30);
    sp = rw(a + 0x2E);
    if (!ss && !sp) { ss = g_hostseg; sp = (uint16_t)(rm_stack_top() - 2); }
    seg(X86_SS, ss);
    g_c->r[X86_SP] = sp;
    for (i = words; i > 0; i--) x86_push16(g_c, tmp[i - 1]);
    seg(X86_CS, ROM_SEG);
    g_c->ip = RM_RET;
    if (how == 0) {                         /* 0300h: an interrupt */
        x86_interrupt(g_c, v);
        return;
    }
    if (how == 2) x86_push16(g_c, (uint16_t)g_c->fl);   /* 0302h: an IRET frame */
    x86_push16(g_c, ROM_SEG);
    x86_push16(g_c, RM_RET);
    seg(X86_CS, rw(a + 0x2C));
    g_c->ip = rw(a + 0x2A);
    if (how == 2) g_c->fl &= ~(X86_IF | X86_TF);
}

/* Real mode called a callback: its registers into the structure, and the
   client's procedure entered with DS:(E)SI at the real-mode stack. */
static void cb_enter(void)
{
    int n = (int)((g_c->ip - 2 - RM_CB) / 4);
    uint32_t a;
    struct save *s;
    static const int order[8] = { X86_DI, X86_SI, X86_BP, -1, X86_BX, X86_DX, X86_CX, X86_AX };
    int i;
    uint16_t rss = g_c->sr[X86_SS];
    uint32_t rsp = g_c->r[X86_SP] & 0xFFFF;

    if (n < 0 || n >= NCB || !g_cb[n].used) { stop("a callback that is not there:", (uint32_t)n); return; }
    a = g_cb[n].lin;
    for (i = 0; i < 8; i++) if (order[i] >= 0) wd(a + (uint32_t)i * 4, g_c->r[order[i]]);
    wd(a + 0x0C, 0);
    ww(a + 0x20, (uint16_t)g_c->fl);
    ww(a + 0x22, g_c->sr[X86_ES]);
    ww(a + 0x24, g_c->sr[X86_DS]);
    ww(a + 0x26, g_c->sr[X86_FS]);
    ww(a + 0x28, g_c->sr[X86_GS]);
    ww(a + 0x2A, (uint16_t)(g_c->ip - 2));
    ww(a + 0x2C, g_c->sr[X86_CS]);
    ww(a + 0x2E, (uint16_t)rsp);
    ww(a + 0x30, rss);
    s = push_save(K_RMCB);
    if (!s) return;
    s->aux = (uint32_t)n;
    to_pm();
    d_set_base(g_desc[g_cbsel >> 3], (uint32_t)rss << 4);
    seg(X86_DS, g_cbsel);
    g_c->r[X86_SI] = rsp;
    seg(X86_ES, g_cb[n].ssel);
    g_c->r[X86_DI] = g_cb[n].soff;
    seg(X86_FS, 0);
    seg(X86_GS, 0);
    host_stack();
    pm_frame(g_c->fl, g_hcs, PM_CBRET);
    g_c->fl &= ~(X86_IF | X86_TF);
    pm_jump(g_cb[n].sel, g_cb[n].off);
}

/* The callback's procedure IRETed: real mode goes on as the structure
   now says. */
static void cb_return(void)
{
    struct save *s;
    uint32_t a;
    static const int order[8] = { X86_DI, X86_SI, X86_BP, -1, X86_BX, X86_DX, X86_CX, X86_AX };
    int i;

    if (!g_depth || g_save[g_depth - 1].kind != K_RMCB) { stop("a callback return with no callback, depth", g_depth); return; }
    s = &g_save[--g_depth];
    a = g_cb[s->aux].lin;
    g_hsp = s->hsp;
    to_rm();
    for (i = 0; i < 8; i++) if (order[i] >= 0) g_c->r[order[i]] = rd(a + (uint32_t)i * 4);
    g_c->fl = (g_c->fl & 0xFFFF0000u) | (rw(a + 0x20) & 0x7FD5u) | 2;
    seg(X86_ES, rw(a + 0x22));
    seg(X86_DS, rw(a + 0x24));
    seg(X86_FS, rw(a + 0x26));
    seg(X86_GS, rw(a + 0x28));
    seg(X86_SS, rw(a + 0x30));
    g_c->r[X86_SP] = rw(a + 0x2E);
    seg(X86_CS, rw(a + 0x2C));
    g_c->ip = rw(a + 0x2A);
}

/* ------------------------------------------------------------------ */
/* INT 31h                                                            */
/* ------------------------------------------------------------------ */

static void int31_(void);

/* Every INT 31h returns through a reload - see reload_segs. */
static void int31(void)
{
    int31_();
    reload_segs();
}

static void int31_(void)
{
    uint16_t ax = W(X86_AX);
    int i;

    cf(0);
    switch (ax) {
    case 0x0000: {                          /* allocate descriptors */
        int n = W(X86_CX);
        if (!n) { fail(0x8021); return; }
        i = d_alloc(n, 1);
        if (i < 0) { fail(0x8011); return; }
        SW(X86_AX, SEL(i));
        return;
    }
    case 0x0001:                            /* free one */
        i = idx_of(W(X86_BX));
        if (i < 0 || g_dused[i] != 1) { fail(0x8022); return; }
        g_dused[i] = 0;
        for (i = 0; i < 6; i++)             /* a register holding it: null */
            if (i != X86_CS && i != X86_SS && g_c->sr[i] == W(X86_BX))
                x86_set_seg(g_c, i, 0);
        return;
    case 0x0002: {                          /* a segment's selector */
        uint16_t s = seg_sel(W(X86_BX));
        if (!s) { fail(0x8011); return; }
        SW(X86_AX, s);
        return;
    }
    case 0x0003: SW(X86_AX, 8); return;
    case 0x0004: case 0x0005: return;       /* lock, unlock: 0.9's reserved */
    case 0x0006:
        i = idx_of(W(X86_BX));
        if (i < 0) { fail(0x8022); return; }
        SW(X86_CX, d_base(g_desc[i]) >> 16);
        SW(X86_DX, d_base(g_desc[i]));
        return;
    case 0x0007:
        i = idx_of(W(X86_BX));
        if (i < 0 || g_dused[i] != 1) { fail(0x8022); return; }
        d_set_base(g_desc[i], (uint32_t)W(X86_CX) << 16 | W(X86_DX));
        return;
    case 0x0008: {
        uint32_t l = (uint32_t)W(X86_CX) << 16 | W(X86_DX);
        i = idx_of(W(X86_BX));
        if (i < 0 || g_dused[i] != 1) { fail(0x8022); return; }
        if (l > 0xFFFFF && (l & 0xFFF) != 0xFFF) { fail(0x8021); return; }
        d_set_limit(g_desc[i], l);
        return;
    }
    case 0x0009: {                          /* access rights */
        uint8_t acc = (uint8_t)W(X86_CX), ext = (uint8_t)(W(X86_CX) >> 8);
        i = idx_of(W(X86_BX));
        if (i < 0 || g_dused[i] != 1) { fail(0x8022); return; }
        if (!(acc & 0x10)) { fail(0x8021); return; }
        g_desc[i][5] = acc;
        g_desc[i][6] = (uint8_t)((g_desc[i][6] & 0x0F) | (ext & 0xD0));
        return;
    }
    case 0x000A: {                          /* a data alias */
        int j = idx_of(W(X86_BX)), k;
        if (j < 0) { fail(0x8022); return; }
        i = d_alloc(1, 1);
        if (i < 0) { fail(0x8011); return; }
        for (k = 0; k < 8; k++) g_desc[i][k] = g_desc[j][k];
        g_desc[i][5] = (uint8_t)((g_desc[i][5] & 0xF0) | 0x02);
        SW(X86_AX, SEL(i));
        return;
    }
    case 0x000B: {
        uint32_t a = g_c->base[X86_ES] + EX(X86_DI);
        int k;
        i = idx_of(W(X86_BX));
        if (i < 0) { fail(0x8022); return; }
        for (k = 0; k < 8; k++) wb(a + (uint32_t)k, g_desc[i][k]);
        return;
    }
    case 0x000C: {
        uint32_t a = g_c->base[X86_ES] + EX(X86_DI);
        int k;
        i = idx_of(W(X86_BX));
        if (i < 0 || g_dused[i] != 1) { fail(0x8022); return; }
        if (!(rb(a + 5) & 0x10)) { fail(0x8021); return; }
        for (k = 0; k < 8; k++) g_desc[i][k] = rb(a + (uint32_t)k);
        return;
    }
    case 0x000D:                            /* a specific one, 0 to 15 */
        i = W(X86_BX) >> 3;
        if (!(W(X86_BX) & 4) || i <= 0 || i >= 16 || g_dused[i]) { fail(0x8011); return; }
        g_dused[i] = 1;
        d_make(i, 0, 0, 0xF2, 0);
        return;

    case 0x0100: {                          /* DOS memory */
        uint16_t paras = W(X86_BX), largest = 0, s, n;
        uint32_t bytes = (uint32_t)paras * 16;
        s = g_dos->alloc(paras, &largest);
        if (!s) { SW(X86_BX, largest); fail(8); return; }
        n = (uint16_t)((bytes + 0xFFFF) >> 16);
        if (!n) n = 1;
        i = d_alloc(n, 1);
        if (i < 0) { g_dos->free(s); fail(0x8011); return; }
        {
            int k;
            for (k = 0; k < n; k++) {
                uint32_t left = bytes - (uint32_t)k * 0x10000;
                d_make(i + k, ((uint32_t)s << 4) + (uint32_t)k * 0x10000,
                       k == 0 ? (bytes ? bytes - 1 : 0) : (left > 0x10000 ? 0xFFFF : left - 1),
                       0xF2, 0);
            }
            for (k = 0; k < NDOS; k++)
                if (!g_dosb[k].seg) { g_dosb[k].seg = s; g_dosb[k].sel = SEL(i); g_dosb[k].n = n; break; }
        }
        SW(X86_AX, s);
        SW(X86_DX, SEL(i));
        return;
    }
    case 0x0101: case 0x0102: {
        int k, j;
        for (k = 0; k < NDOS; k++) if (g_dosb[k].seg && g_dosb[k].sel == W(X86_DX)) break;
        if (k == NDOS) { fail(0x8022); return; }
        if (ax == 0x0101) {
            g_dos->free(g_dosb[k].seg);
            for (j = 0; j < g_dosb[k].n; j++) g_dused[(g_dosb[k].sel >> 3) + j] = 0;
            g_dosb[k].seg = 0;
        } else {
            uint16_t largest = 0;
            int r = g_dos->resize(g_dosb[k].seg, W(X86_BX), &largest);
            if (r) { SW(X86_BX, largest); fail((uint16_t)r); return; }
            d_set_limit(g_desc[g_dosb[k].sel >> 3], W(X86_BX) ? (uint32_t)W(X86_BX) * 16 - 1 : 0);
        }
        return;
    }

    case 0x0200:                            /* real-mode vectors */
        SW(X86_CX, rw((uint32_t)BL() * 4 + 2));
        SW(X86_DX, rw((uint32_t)BL() * 4));
        return;
    case 0x0201:
        ww((uint32_t)BL() * 4, W(X86_DX));
        ww((uint32_t)BL() * 4 + 2, W(X86_CX));
        return;
    case 0x0202:                            /* exception handlers */
        if (BL() >= 32) { fail(0x8021); return; }
        if (g_ex_set[BL()]) { SW(X86_CX, g_ex_sel[BL()]); SEX(X86_DX, g_ex_off[BL()]); }
        else { SW(X86_CX, g_hcs); SEX(X86_DX, PM_EXC + (uint32_t)BL() * 4); }
        return;
    case 0x0203: {
        uint8_t v = BL();
        uint32_t off = EX(X86_DX);
        if (v >= 32) { fail(0x8021); return; }
        g_ex_sel[v] = W(X86_CX);
        g_ex_off[v] = off;
        g_ex_set[v] = !(W(X86_CX) == g_hcs && off == PM_EXC + (uint32_t)v * 4);
        return;
    }
    case 0x0204:                            /* protected-mode vectors */
        SW(X86_CX, g_pv_sel[BL()]);
        SEX(X86_DX, g_pv_off[BL()]);
        return;
    case 0x0205: {
        uint8_t v = BL();
        uint32_t off = EX(X86_DX);
        g_pv_sel[v] = W(X86_CX);
        g_pv_off[v] = off;
        g_pv_hooked[v] = !(W(X86_CX) == g_hcs && off == PM_VEC + (uint32_t)v * 4);
        return;
    }

    case 0x0300: call_rm(0); return;
    case 0x0301: call_rm(1); return;
    case 0x0302: call_rm(2); return;
    case 0x0303: {
        for (i = 0; i < NCB; i++) if (!g_cb[i].used) break;
        if (i == NCB) { fail(0x8015); return; }
        g_cb[i].used = 1;
        g_cb[i].sel = g_c->sr[X86_DS];
        g_cb[i].off = EX(X86_SI);
        g_cb[i].ssel = g_c->sr[X86_ES];
        g_cb[i].soff = EX(X86_DI);
        g_cb[i].lin = g_c->base[X86_ES] + EX(X86_DI);
        SW(X86_CX, ROM_SEG);
        SW(X86_DX, RM_CB + (uint32_t)i * 4);
        return;
    }
    case 0x0304:
        i = (int)((W(X86_DX) - RM_CB) / 4);
        if (W(X86_CX) != ROM_SEG || W(X86_DX) < RM_CB || i >= NCB || !g_cb[i].used) { fail(0x8024); return; }
        g_cb[i].used = 0;
        return;
    case 0x0305:
        SW(X86_AX, 0);
        SW(X86_BX, ROM_SEG); SW(X86_CX, RM_SAVE);
        SW(X86_SI, g_hcs); SEX(X86_DI, PM_SAVE);
        return;
    case 0x0306:
        SW(X86_BX, ROM_SEG); SW(X86_CX, RM_RAW);
        SW(X86_SI, g_hcs); SEX(X86_DI, PM_RAW);
        return;

    case 0x0400:
        SW(X86_AX, 0x005A);
        SW(X86_BX, 0x0001);
        g_c->r[X86_CX] = (g_c->r[X86_CX] & ~0xFFu) | 3;
        SW(X86_DX, 0x0870);
        return;

    case 0x0500: {
        uint32_t a = g_c->base[X86_ES] + EX(X86_DI), total, big = largest_free(&total);
        int k;
        for (k = 0; k < 48; k += 4) wd(a + (uint32_t)k, 0xFFFFFFFFu);
        wd(a + 0x00, big);
        wd(a + 0x04, big / 4096);
        wd(a + 0x08, big / 4096);
        wd(a + 0x0C, (memtop() - XMEM_LO) / 4096);
        wd(a + 0x10, total / 4096);
        wd(a + 0x14, total / 4096);
        wd(a + 0x18, (memtop() - XMEM_LO) / 4096);
        wd(a + 0x1C, total / 4096);
        wd(a + 0x20, 0);
        return;
    }
    case 0x0501: case 0x0503: {
        uint32_t n = (uint32_t)W(X86_BX) << 16 | W(X86_CX);
        if (!n) { fail(0x8021); return; }
        if (ax == 0x0501) {
            i = blk_alloc(n, 0);
            if (i < 0) { fail(0x8013); return; }
        } else {
            i = blk_of((uint32_t)W(X86_SI) << 16 | W(X86_DI), 0);
            if (i < 0) { fail(0x8023); return; }
            if (blk_resize(i, n) != 0) { fail(0x8013); return; }
        }
        SW(X86_BX, g_blk[i].at >> 16);
        SW(X86_CX, g_blk[i].at);
        SW(X86_SI, 0);
        SW(X86_DI, (uint32_t)i + 1);
        return;
    }
    case 0x0502:
        i = blk_of((uint32_t)W(X86_SI) << 16 | W(X86_DI), 0);
        if (i < 0) { fail(0x8023); return; }
        g_blk[i].used = 0;
        return;

    case 0x0600: case 0x0601: case 0x0602: case 0x0603:
    case 0x0702: case 0x0703: case 0x0801:
        return;                             /* nothing pages here */
    case 0x0604:
        SW(X86_BX, 0); SW(X86_CX, 4096);
        return;
    case 0x0800: {                          /* physical addresses are ours */
        uint32_t p = (uint32_t)W(X86_BX) << 16 | W(X86_CX);
        uint32_t n = (uint32_t)W(X86_SI) << 16 | W(X86_DI);
        if (p + n < p || p + n > g_c->memsz) { fail(0x8021); return; }
        return;
    }

    case 0x0900:
        g_c->r[X86_AX] = (g_c->r[X86_AX] & ~0xFFu) | ((g_c->fl & X86_IF) ? 1 : 0);
        g_c->fl &= ~X86_IF;
        return;
    case 0x0901:
        g_c->r[X86_AX] = (g_c->r[X86_AX] & ~0xFFu) | ((g_c->fl & X86_IF) ? 1 : 0);
        g_c->fl |= X86_IF;
        return;
    case 0x0902:
        g_c->r[X86_AX] = (g_c->r[X86_AX] & ~0xFFu) | ((g_c->fl & X86_IF) ? 1 : 0);
        return;

    case 0x0E00: SW(X86_AX, 0); return;     /* no coprocessor, as x86.c says */
    case 0x0E01: return;
    }
    say(15, "DPMI function not answered, AX", ax, 0);
    fail(0x8001);
}

/* ------------------------------------------------------------------ */
/* EMS                                                                */
/* ------------------------------------------------------------------ */

/*
 * **EMS, THE SAME MEMORY A THIRD TIME.** LIM 4.0's expanded memory is
 * pages of sixteen kilobytes a program maps, four at a time, into a page
 * frame below a megabyte - here 64K at E000h. A handle's pages are one
 * block of the pool XMS and DPMI draw on, and a page is MAPPED BY COPYING:
 * the frame holds the live copy of whatever is mapped there, written back
 * to its block when another page takes its place. A board did it with
 * registers; a program cannot tell the difference except by mapping one
 * page twice at once, which this unmaps first. The driver is found the
 * two ways programs looked: the name EMMXXXX0 ten bytes into INT 67h's
 * segment, and a device of that name opened through DOS.
 */
#define EMS_SEG     0xF202u             /* its header: name at +0Ah       */
#define EMS_ENTRY   0x0012u             /* INT 67h: F1 D8 IRET            */
#define EMS_FRAME   0xE0000u
#define EMS_PAGE    0x4000u
#define NEMS        64

static int  g_ems_blk[NEMS];            /* a handle's block, -1 for none  */
static int  g_ems_pages[NEMS];          /* and its pages                  */
static char g_ems_name[NEMS][8];
static uint8_t g_ems_used[NEMS];
static struct { int h, lp; } g_map[4];
static struct { int h, lp; } g_saved[NEMS][4];
static uint8_t g_has_saved[NEMS];
static uint32_t g_ems_maps, g_ems_max;

int dpmih_ems(void) { return g_c && g_c->memsz >= XMEM_LO + 0x100000u; }

static uint32_t ems_page_at(int h, int lp)
{
    return g_blk[g_ems_blk[h]].at + (uint32_t)lp * EMS_PAGE;
}

static void ems_copy(uint32_t to, uint32_t from)
{
    uint32_t k;
    for (k = 0; k < EMS_PAGE; k++) g_c->mem[to + k] = g_c->mem[from + k];
}

static void ems_out(int p)                  /* the frame back to its block */
{
    if (g_map[p].h) ems_copy(ems_page_at(g_map[p].h, g_map[p].lp), EMS_FRAME + (uint32_t)p * EMS_PAGE);
    g_map[p].h = 0;
}

static void ems_in(int p, int h, int lp)
{
    int q;
    ems_out(p);
    if (!h) return;
    for (q = 0; q < 4; q++)                 /* one page in one place      */
        if (g_map[q].h == h && g_map[q].lp == lp) ems_out(q);
    ems_copy(EMS_FRAME + (uint32_t)p * EMS_PAGE, ems_page_at(h, lp));
    g_map[p].h = h;
    g_map[p].lp = lp;
    g_ems_maps++;
}

static int ems_handle(int h)
{
    return h > 0 && h < NEMS && g_ems_used[h] ? h : 0;
}

static uint32_t ems_free_pages(void)
{
    uint32_t total, big = largest_free(&total);
    return big / EMS_PAGE;
}

static uint32_t ems_used_pages(void)
{
    uint32_t n = 0;
    int h;
    for (h = 1; h < NEMS; h++) if (g_ems_used[h]) n += (uint32_t)g_ems_pages[h];
    return n;
}

static void ems_ret(uint8_t ah) { g_c->r[X86_AX] = (g_c->r[X86_AX] & ~0xFF00u) | (uint32_t)ah << 8; }

/* Map logical page lp of h (FFFFh unmaps) at physical page p. */
static uint8_t ems_map(int p, int h, uint16_t lp)
{
    if (p < 0 || p > 3) return 0x8B;
    if (lp == 0xFFFF) { ems_out(p); return 0; }
    if (!ems_handle(h)) return 0x83;
    if (lp >= g_ems_pages[h]) return 0x8A;
    ems_in(p, h, lp);
    return 0;
}

static int ems_alloc(uint32_t pages, int zero_ok)
{
    int h, b = -1;
    if (!pages && !zero_ok) return -0x89;
    if (pages > ems_free_pages()) return pages > ems_free_pages() + ems_used_pages() ? -0x87 : -0x88;
    for (h = 1; h < NEMS && g_ems_used[h]; h++) ;
    if (h == NEMS) return -0x85;
    if (pages) {
        b = blk_alloc(pages * EMS_PAGE, 4);
        if (b < 0) return -0x88;
        zero(g_blk[b].at, pages * EMS_PAGE);
    }
    g_ems_used[h] = 1;
    g_ems_blk[h] = b;
    g_ems_pages[h] = (int)pages;
    g_has_saved[h] = 0;
    for (b = 0; b < 8; b++) g_ems_name[h][b] = 0;
    if (ems_used_pages() > g_ems_max) g_ems_max = ems_used_pages();
    return h;
}

static void ems_free(int h)
{
    int p;
    for (p = 0; p < 4; p++) if (g_map[p].h == h) g_map[p].h = 0;
    if (g_ems_blk[h] >= 0) g_blk[g_ems_blk[h]].used = 0;
    g_ems_used[h] = 0;
}

/* A linear address 57h names, a conventional one or a handle's: the
   frame's addresses go to the page mapped there, the copy that counts
   once ems_out has run. */
static uint32_t ems_where(uint8_t type, uint16_t h, uint16_t off, uint16_t segpg, uint32_t n, int *ok)
{
    *ok = 1;
    if (!type) {
        uint32_t a = ((uint32_t)segpg << 4) + off;
        if (a >= EMS_FRAME && a < EMS_FRAME + 4 * EMS_PAGE) {
            int p = (int)((a - EMS_FRAME) / EMS_PAGE);
            if (g_map[p].h) return ems_page_at(g_map[p].h, g_map[p].lp) + (a - EMS_FRAME) % EMS_PAGE;
        }
        return a;
    }
    if (!ems_handle(h)) { *ok = -0x83; return 0; }
    if (off >= EMS_PAGE || (uint32_t)segpg * EMS_PAGE + off + n > (uint32_t)g_ems_pages[h] * EMS_PAGE) {
        *ok = -0x93;
        return 0;
    }
    return ems_page_at(h, segpg) + off;
}

static void ems(void)
{
    uint8_t ah = AH(), al = AL();
    int h = (int)W(X86_DX), i, p;
    uint32_t es_di = g_c->base[X86_ES] + EX(X86_DI);
    uint32_t ds_si = g_c->base[X86_DS] + EX(X86_SI);

    switch (ah) {
    case 0x40: ems_ret(0); return;                          /* status       */
    case 0x41: SW(X86_BX, EMS_FRAME >> 4); ems_ret(0); return;
    case 0x42:
        SW(X86_BX, ems_free_pages());
        SW(X86_DX, ems_free_pages() + ems_used_pages());
        ems_ret(0);
        return;
    case 0x43: case 0x5A:
        h = ems_alloc(W(X86_BX), ah == 0x5A);
        if (h < 0) { ems_ret((uint8_t)-h); return; }
        SW(X86_DX, (uint32_t)h);
        ems_ret(0);
        return;
    case 0x44: ems_ret(ems_map(al, h, W(X86_BX))); return;
    case 0x45:
        if (!ems_handle(h)) { ems_ret(0x83); return; }
        if (g_has_saved[h]) { ems_ret(0x86); return; }
        ems_free(h);
        ems_ret(0);
        return;
    case 0x46: g_c->r[X86_AX] = (g_c->r[X86_AX] & ~0xFFFFu) | 0x0040; return;
    case 0x47:
        if (!ems_handle(h)) { ems_ret(0x83); return; }
        if (g_has_saved[h]) { ems_ret(0x8D); return; }
        for (p = 0; p < 4; p++) { g_saved[h][p].h = g_map[p].h; g_saved[h][p].lp = g_map[p].lp; }
        g_has_saved[h] = 1;
        ems_ret(0);
        return;
    case 0x48:
        if (!ems_handle(h)) { ems_ret(0x83); return; }
        if (!g_has_saved[h]) { ems_ret(0x8E); return; }
        for (p = 0; p < 4; p++) ems_in(p, ems_handle(g_saved[h][p].h), g_saved[h][p].lp);
        g_has_saved[h] = 0;
        ems_ret(0);
        return;
    case 0x4B:
        for (h = 1, i = 1; h < NEMS; h++) if (g_ems_used[h]) i++;
        SW(X86_BX, (uint32_t)i);
        ems_ret(0);
        return;
    case 0x4C:
        if (h && !ems_handle(h)) { ems_ret(0x83); return; }
        SW(X86_BX, h ? (uint32_t)g_ems_pages[h] : 0);
        ems_ret(0);
        return;
    case 0x4D:
        ww(es_di, 0); ww(es_di + 2, 0);
        for (h = 1, i = 1; h < NEMS; h++)
            if (g_ems_used[h]) {
                ww(es_di + (uint32_t)i * 4, (uint16_t)h);
                ww(es_di + (uint32_t)i * 4 + 2, (uint16_t)g_ems_pages[h]);
                i++;
            }
        SW(X86_BX, (uint32_t)i);
        ems_ret(0);
        return;
    case 0x4E: case 0x4F:                   /* the whole map: 16 bytes   */
        if (ah == 0x4F) {
            if (al == 2) { SW(X86_AX, (W(X86_AX) & 0xFF00) | 16); ems_ret(0); return; }
            ems_ret(0x84);
            return;
        }
        if (al == 3) { g_c->r[X86_AX] = (g_c->r[X86_AX] & ~0xFFFFu) | 16; return; }
        if (al == 0 || al == 2)
            for (p = 0; p < 4; p++) {
                ww(es_di + (uint32_t)p * 4, (uint16_t)g_map[p].h);
                ww(es_di + (uint32_t)p * 4 + 2, (uint16_t)g_map[p].lp);
            }
        if (al == 1 || al == 2) {
            uint32_t src = al == 2 ? ds_si : ds_si;
            int hh[4], lp[4];
            for (p = 0; p < 4; p++) {
                hh[p] = rw(src + (uint32_t)p * 4);
                lp[p] = rw(src + (uint32_t)p * 4 + 2);
            }
            for (p = 0; p < 4; p++) ems_in(p, ems_handle(hh[p]), lp[p]);
        }
        ems_ret(al <= 3 ? 0 : 0x8F);
        return;
    case 0x50: {                            /* map several               */
        int n = (int)W(X86_CX);
        for (i = 0; i < n; i++) {
            uint16_t lp = rw(ds_si + (uint32_t)i * 4), pp = rw(ds_si + (uint32_t)i * 4 + 2);
            uint8_t r;
            p = al ? (int)((((uint32_t)pp << 4) - EMS_FRAME) / EMS_PAGE) : pp;
            if (al && (((uint32_t)pp << 4) < EMS_FRAME || (((uint32_t)pp << 4) - EMS_FRAME) % EMS_PAGE)) {
                ems_ret(0x8B);
                return;
            }
            r = ems_map(p, h, lp);
            if (r) { ems_ret(r); return; }
        }
        ems_ret(0);
        return;
    }
    case 0x51: {                            /* reallocate                */
        uint32_t n = W(X86_BX);
        if (!ems_handle(h)) { ems_ret(0x83); return; }
        for (p = 0; p < 4; p++)
            if (g_map[p].h == h) { if ((uint32_t)g_map[p].lp >= n) g_map[p].h = 0; else ems_out(p); }
        if (!n) {
            if (g_ems_blk[h] >= 0) g_blk[g_ems_blk[h]].used = 0;
            g_ems_blk[h] = -1;
        } else if (g_ems_blk[h] < 0) {
            int b = blk_alloc(n * EMS_PAGE, 4);
            if (b < 0) { ems_ret(0x88); return; }
            zero(g_blk[b].at, n * EMS_PAGE);
            g_ems_blk[h] = b;
        } else if (blk_resize(g_ems_blk[h], n * EMS_PAGE)) {
            ems_ret(0x88);
            return;
        }
        g_ems_pages[h] = (int)n;
        if (ems_used_pages() > g_ems_max) g_ems_max = ems_used_pages();
        for (p = 0; p < 4; p++)             /* moved: map the frame again */
            if (g_map[p].h == h) { g_map[p].h = 0; ems_in(p, h, g_map[p].lp); }
        SW(X86_BX, n);
        ems_ret(0);
        return;
    }
    case 0x52:
        if (!ems_handle(h)) { ems_ret(0x83); return; }
        if (al == 0) { g_c->r[X86_AX] &= ~0xFFu; ems_ret(0); return; }
        if (al == 1) { ems_ret(W(X86_BX) & 0xFF ? 0x91 : 0); return; }
        if (al == 2) { g_c->r[X86_AX] &= ~0xFFu; ems_ret(0); return; }
        ems_ret(0x8F);
        return;
    case 0x53:
        if (!ems_handle(h)) { ems_ret(0x83); return; }
        for (i = 0; i < 8; i++) {
            if (al == 0) wb(es_di + (uint32_t)i, (uint8_t)g_ems_name[h][i]);
            else g_ems_name[h][i] = (char)rb(ds_si + (uint32_t)i);
        }
        ems_ret(al <= 1 ? 0 : 0x8F);
        return;
    case 0x54:
        if (al == 0) {
            for (h = 1, i = 0; h < NEMS; h++)
                if (g_ems_used[h]) {
                    int k;
                    ww(es_di + (uint32_t)i * 10, (uint16_t)h);
                    for (k = 0; k < 8; k++) wb(es_di + (uint32_t)i * 10 + 2 + (uint32_t)k, (uint8_t)g_ems_name[h][k]);
                    i++;
                }
            g_c->r[X86_AX] = (g_c->r[X86_AX] & ~0xFFFFu) | (uint32_t)i;
            return;
        }
        if (al == 1) {
            for (h = 1; h < NEMS; h++) {
                int k, same = g_ems_used[h];
                for (k = 0; k < 8 && same; k++) same = g_ems_name[h][k] == (char)rb(ds_si + (uint32_t)k);
                if (same) { SW(X86_DX, (uint32_t)h); ems_ret(0); return; }
            }
            ems_ret(0xA0);
            return;
        }
        if (al == 2) { SW(X86_BX, NEMS - 1); ems_ret(0); return; }
        ems_ret(0x8F);
        return;
    case 0x57: {                            /* move or exchange a region */
        uint32_t n = rd(ds_si), s, d, k;
        int ok1, ok2;
        for (p = 0; p < 4; p++) if (g_map[p].h) ems_copy(ems_page_at(g_map[p].h, g_map[p].lp), EMS_FRAME + (uint32_t)p * EMS_PAGE);
        s = ems_where(rb(ds_si + 4), rw(ds_si + 5), rw(ds_si + 7), rw(ds_si + 9), n, &ok1);
        d = ems_where(rb(ds_si + 11), rw(ds_si + 12), rw(ds_si + 14), rw(ds_si + 16), n, &ok2);
        if (ok1 < 0 || ok2 < 0) { ems_ret((uint8_t)-(ok1 < 0 ? ok1 : ok2)); return; }
        if (al == 0) {
            if (s < d && d < s + n) for (k = n; k > 0; k--) g_c->mem[d + k - 1] = g_c->mem[s + k - 1];
            else for (k = 0; k < n; k++) g_c->mem[d + k] = g_c->mem[s + k];
        } else {
            for (k = 0; k < n; k++) {
                uint8_t t = g_c->mem[d + k];
                g_c->mem[d + k] = g_c->mem[s + k];
                g_c->mem[s + k] = t;
            }
        }
        for (p = 0; p < 4; p++) if (g_map[p].h) ems_copy(EMS_FRAME + (uint32_t)p * EMS_PAGE, ems_page_at(g_map[p].h, g_map[p].lp));
        ems_ret(0);
        return;
    }
    case 0x58:
        if (al == 0)
            for (p = 0; p < 4; p++) {
                ww(es_di + (uint32_t)p * 4, (uint16_t)((EMS_FRAME + (uint32_t)p * EMS_PAGE) >> 4));
                ww(es_di + (uint32_t)p * 4 + 2, (uint16_t)p);
            }
        SW(X86_CX, 4);
        ems_ret(al <= 1 ? 0 : 0x8F);
        return;
    case 0x59:
        if (al == 0) {
            ww(es_di, EMS_PAGE >> 4); ww(es_di + 2, 0); ww(es_di + 4, 16);
            ww(es_di + 6, 0); ww(es_di + 8, 0);
        } else {
            SW(X86_BX, ems_free_pages());
            SW(X86_DX, ems_free_pages() + ems_used_pages());
        }
        ems_ret(0);
        return;
    }
    say(17, "EMS function not answered, AX", g_c->r[X86_AX] & 0xFFFF, W(X86_BX));
    ems_ret(0x84);
}

/* ------------------------------------------------------------------ */
/* XMS                                                                */
/* ------------------------------------------------------------------ */

static uint32_t xms_lin(uint16_t h, uint32_t off, uint32_t n, int *ok)
{
    int i;
    *ok = 1;
    if (!h) return ((off >> 16) << 4) + (off & 0xFFFF);
    i = blk_of(h, 1);
    if (i < 0 || off + n < off || off + n > g_blk[i].size) { *ok = 0; return 0; }
    return g_blk[i].at + off;
}

static void xms_ok(void) { SW(X86_AX, 1); }
static void xms_err(uint8_t code)
{
    SW(X86_AX, 0);
    g_c->r[X86_BX] = (g_c->r[X86_BX] & ~0xFFu) | code;
}

static void xms(void)
{
    uint32_t total, big;
    int i;

    switch (AH()) {
    case 0x00:
        SW(X86_AX, 0x0300); SW(X86_BX, 0x0300); SW(X86_DX, 0);
        return;
    case 0x01: case 0x02: xms_err(0x90); return;    /* no HMA to have */
    case 0x03: case 0x05: g_c->amask = 0xFFFFFFFFu; xms_ok(); return;
    case 0x04: case 0x06:
        if (!g_on) g_c->amask = 0xFFFFF;
        xms_ok();
        return;
    case 0x07:
        SW(X86_AX, g_c->amask != 0xFFFFF);
        g_c->r[X86_BX] &= ~0xFFu;
        return;
    case 0x08:
        big = largest_free(&total);
        SW(X86_AX, big / 1024 > 0xFFFF ? 0xFFFF : big / 1024);
        SW(X86_DX, total / 1024 > 0xFFFF ? 0xFFFF : total / 1024);
        g_c->r[X86_BX] &= ~0xFFu;
        return;
    case 0x88:
        big = largest_free(&total);
        g_c->r[X86_AX] = big / 1024;
        g_c->r[X86_DX] = total / 1024;
        g_c->r[X86_CX] = memtop() - 1;
        g_c->r[X86_BX] &= ~0xFFu;
        return;
    case 0x09: case 0x89: {
        uint32_t kb = AH() == 0x89 ? g_c->r[X86_DX] : W(X86_DX);
        i = blk_alloc(kb * 1024, 1);
        if (i < 0) { xms_err(0xA0); return; }
        xms_ok();
        SW(X86_DX, (uint32_t)i + 1);
        return;
    }
    case 0x0A:
        i = blk_of(W(X86_DX), 1);
        if (i < 0) { xms_err(0xA2); return; }
        if (g_blk[i].locks) { xms_err(0xAB); return; }
        g_blk[i].used = 0;
        xms_ok();
        return;
    case 0x0B: {
        uint32_t a = g_c->base[X86_DS] + W(X86_SI);
        uint32_t n = rd(a), s, d, k;
        int ok1, ok2;
        s = xms_lin(rw(a + 4), rd(a + 6), n, &ok1);
        d = xms_lin(rw(a + 0x0A), rd(a + 0x0C), n, &ok2);
        if (!ok1) { xms_err(0xA3); return; }
        if (!ok2) { xms_err(0xA5); return; }
        /*
         * **A MOVE DOES NOT WRAP AT A MEGABYTE.** HIMEM.SYS copied with
         * the A20 line its own business, so a move into a block past the
         * HMA reaches it whatever the program did with A20. Through the
         * machine's own access with A20 off, Police Quest 3's first
         * move into XMS landed at 4C780h instead of 14C780h - on its
         * keyboard driver, which the timer then called.
         */
        {
            uint32_t amask = g_c->amask;
            g_c->amask = 0xFFFFFFFFu;
            if (s < d && d < s + n)
                for (k = n; k > 0; k--) wb(d + k - 1, rb(s + k - 1));
            else
                for (k = 0; k < n; k++) wb(d + k, rb(s + k));
            g_c->amask = amask;
        }
        xms_ok();
        return;
    }
    case 0x0C:
        i = blk_of(W(X86_DX), 1);
        if (i < 0) { xms_err(0xA2); return; }
        g_blk[i].locks++;
        xms_ok();
        SW(X86_DX, g_blk[i].at >> 16);
        SW(X86_BX, g_blk[i].at);
        return;
    case 0x0D:
        i = blk_of(W(X86_DX), 1);
        if (i < 0) { xms_err(0xA2); return; }
        if (!g_blk[i].locks) { xms_err(0xAA); return; }
        g_blk[i].locks--;
        xms_ok();
        return;
    case 0x0E: case 0x8E: {
        int free = 0, k;
        i = blk_of(W(X86_DX), 1);
        if (i < 0) { xms_err(0xA2); return; }
        for (k = 0; k < NBLK; k++) if (!g_blk[k].used) free++;
        xms_ok();
        if (AH() == 0x8E) {
            g_c->r[X86_BX] = (uint32_t)g_blk[i].locks << 8;
            SW(X86_CX, (uint32_t)free);
            g_c->r[X86_DX] = g_blk[i].size / 1024;
        } else {
            SW(X86_BX, (uint32_t)g_blk[i].locks << 8 | (uint32_t)(free > 255 ? 255 : free));
            SW(X86_DX, g_blk[i].size / 1024);
        }
        return;
    }
    case 0x0F: case 0x8F: {
        uint32_t kb = AH() == 0x8F ? g_c->r[X86_BX] : W(X86_BX);
        i = blk_of(W(X86_DX), 1);
        if (i < 0) { xms_err(0xA2); return; }
        if (g_blk[i].locks) { xms_err(0xAB); return; }
        if (blk_resize(i, kb * 1024) != 0) { xms_err(0xA0); return; }
        xms_ok();
        return;
    }
    case 0x10: case 0x11: case 0x12:
        xms_err(0xB1);                      /* no upper memory blocks */
        SW(X86_DX, 0);
        return;
    }
    say(16, "XMS function not answered, AH", AH(), 0);
    xms_err(0x80);
}

/* ------------------------------------------------------------------ */
/* What dosrm.c calls                                                 */
/* ------------------------------------------------------------------ */

int dpmih_int2f(struct x86 *c)
{
    uint16_t ax = (uint16_t)c->r[X86_AX];
    int have = c->memsz >= XMEM_LO + 0x100000u;

    if (!have) return 0;
    switch (ax) {
    case 0x1687:
        if (g_on) return 0;
        SW(X86_AX, 0);
        SW(X86_BX, 1);
        c->r[X86_CX] = (c->r[X86_CX] & ~0xFFu) | 3;
        SW(X86_DX, 0x005A);
        SW(X86_SI, HOST_PARAS);
        x86_set_seg(c, X86_ES, ROM_SEG);
        SW(X86_DI, RM_ENTRY);
        return 1;
    case 0x4300:
        c->r[X86_AX] = (c->r[X86_AX] & ~0xFFu) | 0x80;
        return 1;
    case 0x4310:
        x86_set_seg(c, X86_ES, ROM_SEG);
        SW(X86_BX, RM_XMS);
        return 1;
    }
    return 0;
}

void dpmih_trap(struct x86 *c, uint8_t n)
{
    (void)c;
    switch (n) {
    case T_ENTRY:  entry(); return;
    case T_RET:    rm_done(); return;
    case T_VEC:    vec_stub(); return;
    case T_CB:     cb_enter(); return;
    case T_CBRET:  cb_return(); return;
    case T_RAWPM:  raw_to_rm(); return;
    case T_RAWRM:  raw_to_pm(); return;
    case T_XMS:    xms(); return;
    case T_EMS:    ems(); return;
    case T_VENDOR: vendor_call(); return;
    case T_IRQRET:
        if (!g_depth || g_save[g_depth - 1].kind != K_RMIRQ) {
            stop("an interrupt's return with no interrupt, depth", g_depth);
            return;
        }
        restore(&g_save[--g_depth]);
        return;
    case T_EXCRET: {
        uint32_t ip, cs, fl, sp, ss;
        (void)pm_pop();                     /* the error code */
        ip = pm_pop(); cs = pm_pop(); fl = pm_pop(); sp = pm_pop(); ss = pm_pop();
        g_hsp += HOSTLVL;
        if (seg(X86_SS, (uint16_t)ss) || seg(X86_CS, (uint16_t)cs)) return;
        g_c->r[X86_SP] = (g_c->r[X86_SP] & ~g_c->spmask) | (sp & g_c->spmask);
        g_c->ip = ip & g_c->ipmask;
        g_c->fl = (fl & 0x7FD5u) | 2;
        return;
    }
    case T_EXC: {                           /* the default exception handler */
        int v = (int)((g_c->ip - 2 - PM_EXC) / 4);
        uint32_t ip, cs, fl, sp, ss, err;
        (void)pm_pop(); (void)pm_pop();     /* the return to PM_EXCRET */
        err = pm_pop();
        ip = pm_pop(); cs = pm_pop(); fl = pm_pop(); sp = pm_pop(); ss = pm_pop();
        g_hsp += HOSTLVL;
        if (seg(X86_SS, (uint16_t)ss) || seg(X86_CS, (uint16_t)cs)) return;
        g_c->r[X86_SP] = (g_c->r[X86_SP] & ~g_c->spmask) | (sp & g_c->spmask);
        g_c->ip = ip & g_c->ipmask;
        g_c->fl = (fl & 0x7FD5u) | 2;
        exception_as(v, err, 0);            /* what no handler would have done */
        return;
    }
    }
    stop("a host trap that is not known:", n);
}

void dpmih_start(struct x86 *c, const struct dpmih_dos *dos)
{
    static const uint8_t entry_s[] = { 0xF1, T_ENTRY };
    static const uint8_t ret_s[]   = { 0xF1, T_RET };
    static const uint8_t raw_s[]   = { 0xF1, T_RAWRM };
    static const uint8_t retf[]    = { 0xCB };
    static const uint8_t xms_s[]   = { 0xEB, 0x03, 0x90, 0x90, 0x90, 0xF1, T_XMS, 0xCB };
    static const uint8_t irq_s[]   = { 0xF1, T_IRQRET };
    static const uint8_t exc_s[]   = { 0xF1, T_EXCRET };
    static const uint8_t rawp_s[]  = { 0xF1, T_RAWPM };
    static const uint8_t cbr_s[]   = { 0xF1, T_CBRET };
    static const uint8_t ven_s[]   = { 0xF1, T_VENDOR, 0xCB };
    uint8_t s[4];
    int i;

    g_c = c;
    g_dos = dos;
    g_on = 0; g_c32 = 0; g_depth = 0; g_nsegs = 0;
    g_switches = g_calls = g_reflects = 0;
    for (i = 0; i < NDESC; i++) g_dused[i] = 0;
    for (i = 0; i < NBLK; i++) g_blk[i].used = 0;
    for (i = 0; i < NDOS; i++) g_dosb[i].seg = 0;
    for (i = 0; i < NCB; i++) g_cb[i].used = 0;
    for (i = 0; i < 64; i++) g_pmem[i].sel = 0;
    g_desc = 0;
    c->desc = desc_cb;
    c->pmint = pmint;
    c->rmroute = 0;
    if (c->memsz < XMEM_LO + 0x100000u) return;

    rom(RM_ENTRY, entry_s, 2);
    rom(RM_RET, ret_s, 2);
    rom(RM_RAW, raw_s, 2);
    rom(RM_SAVE, retf, 1);
    rom(RM_XMS, xms_s, sizeof(xms_s));
    {                                       /* the EMS driver's header    */
        static const uint8_t hdr[18] = {
            0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0xC0, 0x00, 0x00, 0x00, 0x00,
            'E', 'M', 'M', 'X', 'X', 'X', 'X', '0' };
        static const uint8_t ent[] = { 0xF1, T_EMS, 0xCF };
        int h, p;
        rom((EMS_SEG - ROM_SEG) << 4, hdr, sizeof(hdr));
        rom(((EMS_SEG - ROM_SEG) << 4) + EMS_ENTRY, ent, sizeof(ent));
        ww(0x67 * 4, EMS_ENTRY);
        ww(0x67 * 4 + 2, EMS_SEG);
        for (h = 0; h < NEMS; h++) g_ems_used[h] = 0;
        for (p = 0; p < 4; p++) g_map[p].h = 0;
        g_ems_maps = g_ems_max = 0;
    }
    for (i = 0; i < NCB; i++) {
        s[0] = 0xF1; s[1] = T_CB; s[2] = 0xCB; s[3] = 0;
        rom(RM_CB + (uint32_t)i * 4, s, 4);
    }
    rom(PM_IRQRET, irq_s, 2);
    rom(PM_EXCRET, exc_s, 2);
    rom(PM_RAW, rawp_s, 2);
    rom(PM_SAVE, retf, 1);
    rom(PM_CBRET, cbr_s, 2);
    rom(PM_VENDOR, ven_s, 3);
    for (i = 0; i < 256; i++) {
        s[0] = 0xF1; s[1] = T_VEC; s[2] = 0xCF; s[3] = 0;
        rom(PM_VEC + (uint32_t)i * 4, s, 4);
    }
    for (i = 0; i < 32; i++) {
        s[0] = 0xF1; s[1] = T_EXC; s[2] = 0; s[3] = 0;
        rom(PM_EXC + (uint32_t)i * 4, s, 4);
    }
}

void dpmih_client_end(void)
{
    int i;
    kprintf("dpmih: the client ended after %u mode switches, %u real-mode calls "
            "and %u reflected interrupts\n", g_switches, g_calls, g_reflects);
    for (i = 0; i < NDESC; i++) g_dused[i] = 0;
    for (i = 0; i < NBLK; i++) if (g_blk[i].xms != 1) g_blk[i].used = 0;
    for (i = 0; i < 64; i++) g_pmem[i].sel = 0;
    g_desc = 0;
    for (i = 0; i < NDOS; i++) g_dosb[i].seg = 0;
    for (i = 0; i < NCB; i++) g_cb[i].used = 0;
    g_nsegs = 0;
    g_depth = 0;
    g_on = 0;
    g_c->pm = 0;
    g_c->rmroute = 0;
}

void dpmih_stop(void)
{
    int i, used = 0;
    for (i = 0; i < NBLK; i++) if (g_blk[i].used) used++;
    if (g_on || g_switches)
        kprintf("dpmih: the client made %u mode switches, %u real-mode calls "
                "and %u reflected interrupts; %d memory blocks left\n",
                g_switches, g_calls, g_reflects, used);
    if (g_ems_maps)
        kprintf("dpmih: EMS: %u pages mapped, %u at most allocated\n", g_ems_maps, g_ems_max);
    if (g_c) {
        g_c->rmroute = 0;
        g_c->pm = 0;
        g_c->desc = 0;
        g_c->pmint = 0;
    }
    g_on = 0;
    g_c = 0;
}
