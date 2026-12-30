/*
 * x86check.c - src/kernel/x86.c against the processor it imitates.
 *
 *   sh tools/x86check.sh
 *
 * Built 32-bit on the host, because that is the mode in which the
 * physical CPU will still run DAA, AAA and the rest of what 64-bit mode
 * removed. Every arithmetic instruction is run twice with the same
 * registers and flags: once through the interpreter, as 16-bit real-mode
 * code, and once natively, with its operand-size prefix toggled so that
 * it means the same thing in a 32-bit segment. The results and every flag
 * the SDM DEFINES for that instruction must agree; the undefined ones are
 * masked per instruction rather than per run, so a mask is a claim about
 * the architecture and not about the outcome.
 *
 * A wrong cipher has no symptom and neither does a wrong flag: a game
 * whose ADC loses a carry draws the wrong number on its score line some
 * of the time. Hence a value somebody else computed, which here is the
 * processor.
 *
 * The rest - addressing, the stack, strings, jumps - cannot be compared
 * that way, and is checked against answers worked out by hand at the end.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <signal.h>
#include <setjmp.h>
#include "x86.h"

static sigjmp_buf g_fpe;

static void on_fpe(int sig)
{
    (void)sig;
    siglongjmp(g_fpe, 1);
}

#define A   X86_AF
#define C   X86_CF
#define O   X86_OF
#define P   X86_PF
#define S   X86_SF
#define Z   X86_ZF
#define ALL (C | P | A | Z | S | O)

struct st { uint32_t r[8]; uint32_t fl; };

static uint8_t *g_code;                     /* the native stub, RWX */
static uint8_t *g_mem;
static long g_runs, g_fail, g_skip;

/* ---- the native side ---------------------------------------------- */

static void native(const uint8_t *ins, int n, struct st *s)
{
    uint8_t *p = g_code;
    int i;
    static const uint8_t pro[] = {
        0x55, 0x53, 0x56, 0x57,                 /* push ebp ebx esi edi */
        0x8B, 0x6C, 0x24, 0x14,                 /* mov ebp,[esp+20]     */
        0x8B, 0x45, 0x00, 0x8B, 0x4D, 0x04,     /* eax ecx              */
        0x8B, 0x55, 0x08, 0x8B, 0x5D, 0x0C,     /* edx ebx              */
        0x8B, 0x75, 0x18, 0x8B, 0x7D, 0x1C,     /* esi edi              */
        0xFF, 0x75, 0x20, 0x9D,                 /* push [ebp+32]; popfd */
    };
    static const uint8_t epi[] = {
        0x9C, 0x8F, 0x45, 0x20,                 /* pushfd; pop [ebp+32] */
        0x89, 0x45, 0x00, 0x89, 0x4D, 0x04,
        0x89, 0x55, 0x08, 0x89, 0x5D, 0x0C,
        0x89, 0x75, 0x18, 0x89, 0x7D, 0x1C,
        0x5F, 0x5E, 0x5B, 0x5D, 0xC3,
    };
    for (i = 0; i < (int)sizeof(pro); i++) *p++ = pro[i];
    for (i = 0; i < n; i++) *p++ = ins[i];
    for (i = 0; i < (int)sizeof(epi); i++) *p++ = epi[i];
    ((void (*)(struct st *))g_code)(s);
}

/* Whether the processor raised a divide error on it. */
static int traps(const uint8_t *ins, int n, struct st *s)
{
    if (sigsetjmp(g_fpe, 1)) return 1;
    native(ins, n, s);
    return 0;
}

/* ---- the interpreted side ----------------------------------------- */

static uint8_t no_in(void *x, uint16_t p) { (void)x; (void)p; return 0xFF; }
static void no_out(void *x, uint16_t p, uint8_t v) { (void)x; (void)p; (void)v; }

/* Returns 0, or 1 if the instruction raised an exception. */
static int interp(const uint8_t *ins, int n, struct st *s)
{
    struct x86 c;
    int i;

    memset(&c, 0, sizeof(c));
    memset(g_mem, 0, 0x2000);                   /* the IVT says 0:0 */
    c.mem = g_mem;
    c.amask = 0xFFFFF;
    c.in = no_in;
    c.out = no_out;
    for (i = 0; i < 8; i++) c.r[i] = s->r[i];
    c.r[X86_SP] = 0xFFF0;
    x86_set_seg(&c, X86_CS, 0x1000);
    x86_set_seg(&c, X86_SS, 0x2000);
    x86_set_seg(&c, X86_DS, 0x3000);
    x86_set_seg(&c, X86_ES, 0x3000);
    c.ip = 0x100;
    c.fl = s->fl | 2;
    for (i = 0; i < n; i++) g_mem[0x10100 + i] = ins[i];
    g_mem[0x10100 + n] = 0xF4;
    x86_run(&c, 1);
    if (c.sr[X86_CS] != 0x1000) return 1;
    for (i = 0; i < 8; i++) if (i != X86_SP) s->r[i] = c.r[i];
    s->fl = c.fl;
    return 0;
}

/* ---- one comparison ------------------------------------------------ */

static uint32_t rnd32(void)
{
    static const uint32_t special[] = {
        0, 1, 2, 7, 8, 9, 0x0F, 0x10, 0x7F, 0x80, 0x81, 0xFF, 0x100,
        0x7FFF, 0x8000, 0x8001, 0xFFFF, 0x10000, 0x7FFFFFFF, 0x80000000,
        0x80000001, 0xFFFFFFFF, 0xFFFFFFFE, 0x99, 0x9A, 0xFA, 0x06, 0x60,
    };
    uint32_t v = (uint32_t)rand() << 17 ^ (uint32_t)rand() << 3 ^ (uint32_t)rand();
    if (rand() % 3 == 0) return special[rand() % (int)(sizeof(special) / 4)];
    if (rand() % 4 == 0) return v & 0xFF;
    if (rand() % 4 == 0) return v & 0xFFFF;
    return v;
}

/*
 * `ins` is the instruction as it reads in a 16-bit segment, for operand
 * size sz; `mask` the flags the SDM defines for it. The 32-bit form is the
 * same bytes with 66h present where the 16-bit form lacks it and absent
 * where it has it.
 */
static const char *g_name;

static void check(const uint8_t *ins, int n, int sz, uint32_t mask, uint32_t rmask)
{
    uint8_t a[16], b[16];
    int na = 0, nb = 0, i;
    struct st in, x, y;

    if (sz == 4) a[na++] = 0x66;
    if (sz == 2) b[nb++] = 0x66;
    for (i = 0; i < n; i++) { a[na++] = ins[i]; b[nb++] = ins[i]; }

    for (i = 0; i < 8; i++) in.r[i] = rnd32();
    in.r[X86_SP] = 0;
    in.r[X86_BP] = 0;
    in.fl = (rnd32() & ALL) | 0x202;
    x = in;
    y = in;
    g_runs++;
    if (interp(a, na, &x)) {
        /* A divide error here must be one on the processor too, or a
           wrong range check is invisible: ask it, under a handler. */
        g_skip++;
        if (!traps(b, nb, &y)) {
            x = y;
            x.fl = ~y.fl;
            mask = ALL;                             /* it did not trap */
            goto bad;
        }
        return;
    }
    native(b, nb, &y);

    for (i = 0; i < 8; i++) {
        uint32_t m = (i == X86_AX ? rmask : 0xFFFFFFFFu);
        if (i == X86_SP || i == X86_BP) continue;
        if ((x.r[i] & m) != (y.r[i] & m)) goto bad;
    }
    if ((x.fl & mask) != (y.fl & mask)) goto bad;
    return;
bad:
    if (++g_fail <= 40) {
        printf("DIFFERS %s:", g_name);
        for (i = 0; i < n; i++) printf(" %02x", ins[i]);
        printf(" (size %d)\n   in ", sz);
        for (i = 0; i < 8; i++) printf(" %08x", in.r[i]);
        printf(" fl %03x\n  ours", in.fl & 0xFFF);
        for (i = 0; i < 8; i++) printf(" %08x", x.r[i]);
        printf(" fl %03x\n   cpu", x.fl & 0xFFF & mask);
        for (i = 0; i < 8; i++) printf(" %08x", y.r[i]);
        printf(" fl %03x\n", y.fl & 0xFFF & mask);
    }
}

/* A modrm byte naming two of AX CX DX BX SI DI - never SP or BP. */
static uint8_t rr(int sz)
{
    static const int ok[] = { 0, 1, 2, 3, 6, 7 };
    if (sz == 1) return (uint8_t)(0xC0 | (rand() & 7) << 3 | (rand() & 7));
    return (uint8_t)(0xC0 | ok[rand() % 6] << 3 | ok[rand() % 6]);
}

static uint8_t r1(int sz, int reg)
{
    uint8_t m = rr(sz);
    return (uint8_t)((m & 0xC7) | reg << 3);
}

#define N 3000

static void forms(void)
{
    int op, sz, k, cc;
    uint8_t i[8];
    static const int sizes[] = { 1, 2, 4 };

    g_name = "alu";
    for (op = 0; op < 8; op++)
        for (k = 0; k < 3; k++)
            for (cc = 0; cc < N; cc++) {
                sz = sizes[k];
                i[0] = (uint8_t)(op << 3 | (sz > 1) | (rand() & 2));
                i[1] = rr(sz);
                check(i, 2, sz, (op == 1 || op == 4 || op == 6) ? ALL & ~A : ALL, ~0u);
            }
    g_name = "alu imm";
    for (op = 0; op < 8; op++)
        for (k = 0; k < 3; k++)
            for (cc = 0; cc < N; cc++) {
                uint32_t v = rnd32();
                int n;
                sz = sizes[k];
                i[0] = sz == 1 ? 0x80 : (rand() & 1) ? 0x83 : 0x81;
                i[1] = r1(sz, op);
                n = 2;
                if (i[0] != 0x81) i[n++] = (uint8_t)v;
                else { int b; for (b = 0; b < sz; b++) i[n++] = (uint8_t)(v >> 8 * b); }
                check(i, n, sz, (op == 1 || op == 4 || op == 6) ? ALL & ~A : ALL, ~0u);
            }
    g_name = "test";
    for (k = 0; k < 3; k++)
        for (cc = 0; cc < N; cc++) {
            sz = sizes[k];
            i[0] = (uint8_t)(0x84 | (sz > 1));
            i[1] = rr(sz);
            check(i, 2, sz, ALL & ~A, ~0u);
        }
    g_name = "inc dec neg not";
    for (op = 0; op < 4; op++)
        for (k = 0; k < 3; k++)
            for (cc = 0; cc < N; cc++) {
                sz = sizes[k];
                if (op < 2) { i[0] = (uint8_t)(0xFE | (sz > 1)); i[1] = r1(sz, op); }
                else { i[0] = (uint8_t)(0xF6 | (sz > 1)); i[1] = r1(sz, op); }
                check(i, 2, sz, ALL, ~0u);
            }
    g_name = "inc dec short";
    for (k = 1; k < 3; k++)
        for (cc = 0; cc < N; cc++) {
            static const int ok[] = { 0, 1, 2, 3, 6, 7 };
            sz = sizes[k];
            i[0] = (uint8_t)(0x40 | (rand() & 8) | ok[rand() % 6]);
            check(i, 1, sz, ALL, ~0u);
        }
    g_name = "mul imul";
    for (op = 4; op < 6; op++)
        for (k = 0; k < 3; k++)
            for (cc = 0; cc < N; cc++) {
                sz = sizes[k];
                i[0] = (uint8_t)(0xF6 | (sz > 1));
                i[1] = r1(sz, op);
                check(i, 2, sz, C | O, ~0u);
            }
    g_name = "div idiv";
    for (op = 6; op < 8; op++)
        for (k = 0; k < 3; k++)
            for (cc = 0; cc < N * 3; cc++) {
                sz = sizes[k];
                i[0] = (uint8_t)(0xF6 | (sz > 1));
                i[1] = r1(sz, op);
                /* Not AX or DX as divisor: the dividend is in them. */
                if ((i[1] & 7) == 0 || (i[1] & 7) == 2 || (sz == 1 && (i[1] & 7) == 4))
                    continue;
                check(i, 2, sz, 0, ~0u);
            }
    g_name = "imul 2 and 3";
    for (k = 1; k < 3; k++)
        for (cc = 0; cc < N; cc++) {
            uint32_t v = rnd32();
            int b, n;
            sz = sizes[k];
            switch (cc % 3) {
            case 0: i[0] = 0x0F; i[1] = 0xAF; i[2] = rr(sz); n = 3; break;
            case 1: i[0] = 0x6B; i[1] = rr(sz); i[2] = (uint8_t)v; n = 3; break;
            default:
                i[0] = 0x69; i[1] = rr(sz); n = 2;
                for (b = 0; b < sz; b++) i[n++] = (uint8_t)(v >> 8 * b);
            }
            check(i, n, sz, C | O, ~0u);
        }
    g_name = "shift rotate";
    for (op = 0; op < 8; op++)
        for (k = 0; k < 3; k++)
            for (cc = 0; cc < N; cc++) {
                uint32_t cnt = (uint32_t)(rand() % 3 == 0 ? 1 : rand() & 0x3F);
                uint32_t mask, bits;
                int n;
                sz = sizes[k];
                bits = (uint32_t)sz * 8;
                switch (rand() % 3) {
                case 0: i[0] = (uint8_t)(0xD0 | (sz > 1)); i[1] = r1(sz, op); n = 2; cnt = 1; break;
                case 1: i[0] = (uint8_t)(0xC0 | (sz > 1)); i[1] = r1(sz, op); i[2] = (uint8_t)cnt; n = 3; break;
                default:
                    i[0] = (uint8_t)(0xD2 | (sz > 1));
                    i[1] = r1(sz, op);
                    /* the count is CL, so CX cannot be the operand */
                    if ((i[1] & 7) == 1 || (sz == 1 && (i[1] & 7) == 5)) i[1] = (uint8_t)((i[1] & 0xF8) | 3);
                    n = 2;
                    cnt = 0xFFFF;                 /* whatever CL holds */
                }
                if (op < 4) mask = C | O;
                else mask = ALL & ~A;
                if (cnt != 1) mask &= ~O;
                if ((op == 4 || op == 5 || op == 6) && cnt != 0xFFFF && (cnt & 31) >= bits)
                    mask &= ~C;
                if (cnt == 0xFFFF) mask &= ~(C | O); /* unknown count: values only, and SZP */
                if (cnt == 0xFFFF && op < 4) mask = 0;
                check(i, n, sz, mask, ~0u);
            }
    g_name = "shld shrd";
    for (k = 1; k < 3; k++)
        for (cc = 0; cc < N; cc++) {
            uint32_t cnt = (uint32_t)(rand() % ((int)sizes[k] * 8) + 1);
            sz = sizes[k];
            i[0] = 0x0F;
            i[1] = (uint8_t)((rand() & 1) ? 0xA4 : 0xAC);
            i[2] = rr(sz);
            i[3] = (uint8_t)cnt;
            check(i, 4, sz, (cnt == 1 ? ALL : ALL & ~O) & ~A, ~0u);
        }
    g_name = "bt";
    for (k = 1; k < 3; k++)
        for (cc = 0; cc < N; cc++) {
            static const uint8_t ops[] = { 0xA3, 0xAB, 0xB3, 0xBB };
            sz = sizes[k];
            i[0] = 0x0F;
            if (rand() & 1) {
                i[1] = ops[rand() & 3];
                i[2] = rr(sz);
                check(i, 3, sz, C, ~0u);
            } else {
                i[1] = 0xBA;
                i[2] = r1(sz, 4 + (rand() & 3));
                i[3] = (uint8_t)rand();
                check(i, 4, sz, C, ~0u);
            }
        }
    g_name = "bsf bsr";
    for (k = 1; k < 3; k++)
        for (cc = 0; cc < N; cc++) {
            sz = sizes[k];
            i[0] = 0x0F;
            i[1] = (uint8_t)((rand() & 1) ? 0xBC : 0xBD);
            i[2] = rr(sz);
            if (((i[2] >> 3) & 7) == (i[2] & 7)) continue;
            check(i, 3, sz, Z, ~0u);
        }
    g_name = "movzx movsx";
    for (k = 1; k < 3; k++)
        for (cc = 0; cc < N; cc++) {
            static const uint8_t ops[] = { 0xB6, 0xB7, 0xBE, 0xBF };
            sz = sizes[k];
            i[0] = 0x0F;
            i[1] = ops[rand() & 3];
            i[2] = (i[1] & 1) ? rr(2) : rr(1);
            if (i[1] & 1) i[2] = (uint8_t)((i[2] & 0xC7) | (rr(sz) & 0x38));
            else if (((i[2] >> 3) & 7) == 4 || ((i[2] >> 3) & 7) == 5) continue;
            check(i, 3, sz, ALL, ~0u);
        }
    g_name = "setcc";
    for (cc = 0; cc < N * 4; cc++) {
        i[0] = 0x0F;
        i[1] = (uint8_t)(0x90 | (rand() & 15));
        i[2] = (uint8_t)(0xC0 | (rand() & 7));
        check(i, 3, 2, ALL, ~0u);
    }
    g_name = "cbw cwd";
    for (k = 1; k < 3; k++)
        for (cc = 0; cc < N; cc++) {
            sz = sizes[k];
            i[0] = (uint8_t)(0x98 | (rand() & 1));
            check(i, 1, sz, ALL, ~0u);
        }
    g_name = "bcd";
    for (cc = 0; cc < N * 6; cc++) {
        static const uint8_t ops[] = { 0x27, 0x2F, 0x37, 0x3F };
        int w = rand() % 6;
        uint32_t mask;
        if (w < 4) {
            i[0] = ops[w];
            mask = w < 2 ? ALL & ~O : C | A;
            check(i, 1, 2, mask, ~0u);
        } else {
            i[0] = (uint8_t)(w == 4 ? 0xD4 : 0xD5);
            i[1] = (uint8_t)(rand() % 3 == 0 ? 10 : rand());
            if (!i[1] && w == 4) continue;
            check(i, 2, 2, S | Z | P, ~0u);
        }
    }
    g_name = "flags";
    for (cc = 0; cc < N; cc++) {
        static const uint8_t ops[] = { 0xF5, 0xF8, 0xF9, 0x9E, 0x9F, 0xD6 };
        i[0] = ops[rand() % 6];
        if (i[0] == 0xD6) continue;             /* SALC is not in 32-bit gas */
        check(i, 1, 2, ALL, ~0u);
    }
    g_name = "xchg mov";
    for (k = 0; k < 3; k++)
        for (cc = 0; cc < N; cc++) {
            static const uint8_t ops[] = { 0x86, 0x88, 0x8A };
            sz = sizes[k];
            i[0] = (uint8_t)(ops[rand() % 3] | (sz > 1));
            i[1] = rr(sz);
            check(i, 2, sz, ALL, ~0u);
        }
}

/* ---- known answers ------------------------------------------------- */

static int g_known_fail;

static struct x86 *boot(const uint8_t *code, int n)
{
    static struct x86 c;
    int i;

    memset(&c, 0, sizeof(c));
    memset(g_mem, 0, X86_MEM);
    c.mem = g_mem;
    c.amask = 0xFFFFF;
    c.in = no_in;
    c.out = no_out;
    x86_set_seg(&c, X86_CS, 0x1000);
    x86_set_seg(&c, X86_SS, 0x2000);
    x86_set_seg(&c, X86_DS, 0x3000);
    x86_set_seg(&c, X86_ES, 0x4000);
    c.r[X86_SP] = 0x1000;
    c.ip = 0;
    c.fl = 2;
    for (i = 0; i < n; i++) g_mem[0x10000 + i] = code[i];
    g_mem[0x10000 + n] = 0xF4;
    return &c;
}

static void expect(const char *what, uint32_t got, uint32_t want)
{
    if (got == want) return;
    g_known_fail++;
    printf("WRONG %s: %x, should be %x\n", what, got, want);
}

static void known(void)
{
    struct x86 *c;

    /* [bp+si+5] is in SS, [bx+di-2] in DS: mov word [bp+si+5],1234h ;
       mov ax,[bp+si+5] ; mov word [bx+di-2],5678h */
    {
        static const uint8_t p[] = {
            0xBD, 0x10, 0x00, 0xBE, 0x20, 0x00,         /* bp=10 si=20 */
            0xC7, 0x42, 0x05, 0x34, 0x12,
            0x8B, 0x42, 0x05,
            0xBB, 0x00, 0x01, 0xBF, 0x02, 0x00,         /* bx=100 di=2 */
            0xC7, 0x41, 0xFE, 0x78, 0x56,
        };
        c = boot(p, sizeof(p));
        x86_run(c, 100);
        expect("[bp+si+5] goes to SS", x86_rd16(c, 0x20000 + 0x35), 0x1234);
        expect("and comes back", c->r[X86_AX] & 0xFFFF, 0x1234);
        expect("[bx+di-2] goes to DS", x86_rd16(c, 0x30000 + 0x100), 0x5678);
    }
    /* rep movsb backwards, then repne scasb */
    {
        static const uint8_t p[] = {
            0xBE, 0x03, 0x00, 0xBF, 0x03, 0x00, 0xB9, 0x04, 0x00,
            0xFD, 0xF3, 0xA4, 0xFC,                     /* std; rep movsb; cld */
            0xBF, 0x00, 0x00, 0xB9, 0x10, 0x00, 0xB0, 0x33,
            0xF2, 0xAE,                                 /* repne scasb for '3' */
        };
        c = boot(p, sizeof(p));
        g_mem[0x30000] = '1'; g_mem[0x30001] = '2'; g_mem[0x30002] = '3'; g_mem[0x30003] = '4';
        x86_run(c, 100);
        expect("rep movsb copied backwards", g_mem[0x40000], '1');
        expect("all four", g_mem[0x40003], '4');
        expect("si ran down past the start", c->r[X86_SI] & 0xFFFF, 0xFFFF);
        expect("repne scasb stopped after the match", c->r[X86_DI] & 0xFFFF, 3);
        expect("with cx counting what was left", c->r[X86_CX] & 0xFFFF, 0x0D);
    }
    /* call near, ret 2, loop, jcxz */
    {
        static const uint8_t p[] = {
            0x6A, 0x07,                                 /* push 7 */
            0xE8, 0x08, 0x00,                           /* call +8 -> 0x0D */
            0xB9, 0x05, 0x00, 0x43, 0xE2, 0xFD,         /* cx=5; inc bx; loop */
            0xEB, 0x04,                                 /* jmp +4 */
            0x40, 0xC2, 0x02, 0x00,                     /* inc ax; ret 2 */
            0xE3, 0x01, 0x90, 0x41,                     /* jcxz +1 ; nop ; inc cx */
        };
        c = boot(p, sizeof(p));
        x86_run(c, 100);
        expect("the call ran", c->r[X86_AX] & 0xFFFF, 1);
        expect("loop ran five times", c->r[X86_BX] & 0xFFFF, 5);
        expect("ret 2 took the argument off", c->r[X86_SP] & 0xFFFF, 0x1000);
        expect("jcxz jumped over the nop to inc cx", c->r[X86_CX] & 0xFFFF, 1);
    }
    /* pusha, popa, enter, leave */
    {
        static const uint8_t p[] = {
            0xB8, 0x11, 0x11, 0xBB, 0x22, 0x22, 0x60,   /* pusha */
            0x31, 0xC0, 0x31, 0xDB, 0x61,               /* zero; popa */
            0xC8, 0x08, 0x00, 0x00, 0xC9,               /* enter 8,0; leave */
        };
        c = boot(p, sizeof(p));
        x86_run(c, 100);
        expect("popa put ax back", c->r[X86_AX] & 0xFFFF, 0x1111);
        expect("and bx", c->r[X86_BX] & 0xFFFF, 0x2222);
        expect("enter and leave are a pair", c->r[X86_SP] & 0xFFFF, 0x1000);
    }
    /* CPU detection, the 386 answer: pushf; pop ax; or ax,7000h; push ax;
       popf; pushf; pop bx - and bit 15 does not stick */
    {
        static const uint8_t p[] = {
            0x9C, 0x58, 0x0D, 0x00, 0xF0, 0x50, 0x9D, 0x9C, 0x5B,
        };
        c = boot(p, sizeof(p));
        x86_run(c, 100);
        expect("bits 12-14 stick and 15 does not", c->r[X86_BX] & 0xF000, 0x7000);
    }
    /* and real mode reads as V86 under a host: smsw ax has PE set */
    {
        static const uint8_t p[] = { 0x0F, 0x01, 0xE0 };
        c = boot(p, sizeof(p));
        x86_run(c, 100);
        expect("SMSW says PE", c->r[X86_AX] & 1, 1);
    }
    /* and IOPL cannot be cleared: push 0; popf; pushf; pop bx */
    {
        static const uint8_t p[] = { 0x6A, 0x00, 0x9D, 0x9C, 0x5B };
        c = boot(p, sizeof(p));
        x86_run(c, 100);
        expect("IOPL stays 3", c->r[X86_BX] & 0xF000, 0x3000);
    }
    /* int 21h through the vector table, and iret */
    {
        static const uint8_t p[] = { 0xCD, 0x21, 0x40 };
        c = boot(p, sizeof(p));
        g_mem[0x84] = 0x00; g_mem[0x85] = 0x02;         /* 21h -> 0000:0200 */
        g_mem[0x86] = 0x00; g_mem[0x87] = 0x00;
        g_mem[0x200] = 0x43; g_mem[0x201] = 0xCF;       /* inc bx; iret */
        c->fl |= X86_IF;
        x86_run(c, 100);
        expect("the handler ran", c->r[X86_BX] & 0xFFFF, 1);
        expect("and returned past the int", c->r[X86_AX] & 0xFFFF, 1);
        expect("with IF back", (c->fl & X86_IF) ? 1 : 0, 1);
    }
    /* an unknown instruction is INT 6 at itself: 0F FF */
    {
        static const uint8_t p[] = { 0x0F, 0xFF };
        c = boot(p, sizeof(p));
        g_mem[0x18] = 0x00; g_mem[0x19] = 0x03;
        g_mem[0x300] = 0xF4;
        x86_run(c, 10);
        expect("#UD went through vector 6 to the HLT", c->ip, 0x301);
        expect("pushing the faulting IP", x86_rd16(c, 0x20000 + 0x1000 - 6), 0);
    }
    /* Every short and near Jcc against the SETcc of the same condition,
       which the processor has already vouched for above: setcc al;
       jcc +2; mov bl,1 ... and the two must disagree (bl set iff not taken). */
    {
        int cc, f, near;
        for (near = 0; near < 2; near++)
            for (cc = 0; cc < 16; cc++)
                for (f = 0; f < 64; f++) {
                    uint8_t p[12];
                    int n = 0;
                    p[n++] = 0x0F; p[n++] = (uint8_t)(0x90 | cc); p[n++] = 0xC0;
                    if (near) { p[n++] = 0x0F; p[n++] = (uint8_t)(0x80 | cc); p[n++] = 2; p[n++] = 0; }
                    else { p[n++] = (uint8_t)(0x70 | cc); p[n++] = 2; }
                    p[n++] = 0xB3; p[n++] = 0x01;           /* mov bl,1 */
                    c = boot(p, n);
                    c->fl = 2 | ((uint32_t)(f & 1) ? X86_CF : 0) | ((f & 2) ? X86_PF : 0)
                          | ((f & 4) ? X86_ZF : 0) | ((f & 8) ? X86_SF : 0)
                          | ((f & 16) ? X86_OF : 0);
                    x86_run(c, 10);
                    if ((c->r[X86_AX] & 1) == (c->r[X86_BX] & 1))
                        expect(near ? "a near Jcc and its SETcc agree"
                                    : "a short Jcc and its SETcc agree", cc, 0x100);
                }
    }
    /* FFFF:0010 is linear 0 with A20 off, and the BIOS is a ROM */
    {
        static const uint8_t p[] = {
            0xB8, 0xFF, 0xFF, 0x8E, 0xD8,                /* ds = ffff */
            0xC7, 0x06, 0x10, 0x00, 0xCD, 0xAB,          /* mov [0010],abcd */
            0xC6, 0x06, 0x00, 0x00, 0x55,                /* mov byte [0],55 */
        };
        c = boot(p, sizeof(p));
        x86_run(c, 100);
        expect("FFFF:0010 wraps to 0", x86_rd16(c, 0), 0xABCD);
        expect("FFFF:0000 is ROM", g_mem[0xFFFF0], 0);
    }
}

int main(void)
{
    g_code = mmap(0, 4096, PROT_READ | PROT_WRITE | PROT_EXEC,
                  MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    g_mem = calloc(1, X86_MEM);
    if (g_code == MAP_FAILED || !g_mem) { printf("no memory\n"); return 2; }
    signal(SIGFPE, on_fpe);
    srand(18);
    forms();
    known();
    printf("x86check: %ld instructions against the processor, %ld differ, "
           "%ld skipped as divide errors; %d known answers wrong\n",
           g_runs, g_fail, g_skip, g_known_fail);
    return g_fail || g_known_fail;
}
