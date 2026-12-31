/*
 * x86bench.c - how many host nanoseconds src/kernel/x86.c spends on one
 * guest instruction, on the host.
 *
 *   sh tools/x86bench.sh
 *
 * Written for 18.17, December 2026: profiled inside the kernel with the
 * processor's cycle counter, the interpreter's own work was 73 to 85 per
 * cent of a DOS program's wall time under QEMU - Wolfenstein 3D's real
 * mode, One Must Fall 2097's DOS/4GW code and DOOM under DOS/32A alike.
 * This asks the same interpreter on the host, over two loops that look
 * like a game's inner ones: a table read through an index, arithmetic,
 * a multiply and a store, once as 16-bit code and once as 32-bit code
 * with a SIB byte and 32-bit immediates. The answer then was about 14 ns
 * an instruction for both - so the slowness was QEMU's - and a faster
 * fetch, tried against it, gained nothing.
 *
 * It is a measurement, not a check - tools/x86check.sh is what says the
 * interpreter is still right after it is made faster.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "x86.h"

static uint8_t noin(void *x, uint16_t p) { (void)x; (void)p; return 0xFF; }
static void noout(void *x, uint16_t p, uint8_t v) { (void)x; (void)p; (void)v; }
static uint8_t novr(void *x, uint32_t a) { (void)x; (void)a; return 0; }
static void novw(void *x, uint32_t a, uint8_t v) { (void)x; (void)a; (void)v; }

/* 16-bit: mov cx,FFFFh; L: mov ax,[bx+si+8]; add ax,dx; imul ax,ax,3;
   mov [bx+di],ax; inc bx; inc bx; and bx,7FEh; dec cx; jnz L; hlt */
static const uint8_t LOOP16[] = {
    0xB9, 0xFF, 0xFF,
    0x8B, 0x40, 0x08, 0x01, 0xD0, 0x6B, 0xC0, 0x03, 0x89, 0x01,
    0x43, 0x43, 0x81, 0xE3, 0xFE, 0x07, 0x49, 0x75, 0xED, 0xF4,
};

/* 32-bit: mov ecx,F4240h; L: mov eax,[esi+ebx*4+8]; add eax,edx;
   imul eax,eax,3; mov [edi+ebx*4],eax; inc ebx; and ebx,3FFh; dec ecx;
   jnz L; hlt */
static const uint8_t LOOP32[] = {
    0xB9, 0x40, 0x42, 0x0F, 0x00,
    0x8B, 0x44, 0x9E, 0x08, 0x01, 0xD0, 0x6B, 0xC0, 0x03, 0x89, 0x04, 0x9F,
    0x43, 0x81, 0xE3, 0xFF, 0x03, 0x00, 0x00, 0x49, 0x75, 0xEA, 0xF4,
};

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static double bench(int big, int rounds)
{
    static struct x86 c;
    uint8_t *mem = calloc(1, X86_MEM);
    uint64_t total = 0;
    double t0, t;
    int r;

    memcpy(mem + 0x1000, big ? LOOP32 : LOOP16, big ? sizeof LOOP32 : sizeof LOOP16);
    t0 = now();
    for (r = 0; r < rounds; r++) {
        memset(&c, 0, sizeof c);
        c.mem = mem;
        c.memsz = X86_MEM;
        c.amask = big ? 0xFFFFFFFFu : 0xFFFFF;
        c.in = noin; c.out = noout; c.vread = novr; c.vwrite = novw;
        c.vlo = 0xA0000; c.vlen = 0x20000;
        c.big[X86_CS] = (uint8_t)big;
        c.ipmask = big ? 0xFFFFFFFFu : 0xFFFF;
        c.spmask = big ? 0xFFFFFFFFu : 0xFFFF;
        c.ip = 0x1000;
        c.r[X86_SI] = 0x10000; c.r[X86_DI] = 0x20000; c.r[X86_SP] = 0x8000;
        if (!big) { c.r[X86_SI] = 0x100; c.r[X86_DI] = 0x200; }
        while (!c.halted) x86_run(&c, 1u << 20);
        total += c.count;
    }
    t = now() - t0;
    free(mem);
    printf("%s: %llu instructions in %.3f s, %.1f ns an instruction, %.1f million a second\n",
           big ? "32-bit" : "16-bit", (unsigned long long)total, t, t * 1e9 / total,
           total / t / 1e6);
    return t * 1e9 / total;
}

int main(int argc, char **argv)
{
    int rounds = argc > 1 ? atoi(argv[1]) : 20;
    bench(0, rounds * 10);
    bench(1, rounds);
    return 0;
}
