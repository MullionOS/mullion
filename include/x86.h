#ifndef WIN311_X86_H
#define WIN311_X86_H

#include "types.h"

/*
 * An 8086 interpreter, for real-mode DOS code - milestone 18.4. See x86.c.
 *
 * It knows nothing about DOS, the BIOS, a VFS or a screen: memory is a
 * buffer, ports and the video window are callbacks, and the machine
 * around it is somebody else's. That is what lets tools/x86check.c build
 * it on the host and compare it with the physical processor instruction
 * by instruction, which is region.c's rule for an algebra and riff.c's
 * for a format, applied to a CPU.
 *
 * It is a 386 in real mode: the 8086 set, the 186's, and the 386's
 * operand and address size prefixes with the instructions that need them,
 * because a program of 1991 asks which processor it has and some take
 * the 386 path when they can.
 */

enum { X86_ES, X86_CS, X86_SS, X86_DS, X86_FS, X86_GS };
enum { X86_AX, X86_CX, X86_DX, X86_BX, X86_SP, X86_BP, X86_SI, X86_DI };

#define X86_CF 0x0001u
#define X86_PF 0x0004u
#define X86_AF 0x0010u
#define X86_ZF 0x0040u
#define X86_SF 0x0080u
#define X86_TF 0x0100u
#define X86_IF 0x0200u
#define X86_DF 0x0400u
#define X86_OF 0x0800u

/* The size of the memory buffer: a megabyte, and the 64K above it that a
   segment of 0xFFFF reaches when A20 is on - plus slack for a word read
   at the very last byte. */
#define X86_MEM (0x110000u + 16)

struct x86 {
    uint32_t r[8];              /* EAX ECX EDX EBX ESP EBP ESI EDI        */
    uint16_t sr[6];             /* ES CS SS DS FS GS                      */
    uint32_t base[6];           /* sr << 4                                */
    uint32_t ip;
    uint32_t fl;
    uint8_t *mem;               /* X86_MEM bytes                          */
    uint32_t amask;             /* 0xFFFFF while A20 is off               */

    /* The machine around it. */
    void    *ctx;
    uint8_t (*in)(void *ctx, uint16_t port);
    void    (*out)(void *ctx, uint16_t port, uint8_t v);
    uint8_t (*vread)(void *ctx, uint32_t lin);
    void    (*vwrite)(void *ctx, uint32_t lin, uint8_t v);
    uint32_t vlo, vlen;         /* linear range routed to vread/vwrite    */
    /* `F1 nn`, which no program executes, is a call into the machine:
       the BIOS and DOS are stubs in memory made of these. */
    void    (*trap)(void *ctx, struct x86 *c, uint8_t n);
    /* An external interrupt: `intr` says one may be pending and `ack`
       answers its vector, or -1 if it went away. */
    int      intr;
    int    (*ack)(void *ctx);

    int      halted;            /* HLT, until an interrupt                */
    int      stop;              /* the machine asked the loop to end      */
    int      inhibit;           /* after STI, MOV SS and POP SS           */
    uint64_t count;             /* instructions executed                  */

    /* The last instruction this did not know, for the log. */
    uint16_t bad_cs;
    uint32_t bad_ip;
    uint8_t  bad[4];
    uint32_t bads;
};

/* Run until `n` instructions, a HLT, or `stop`. Returns the number run. */
uint32_t x86_run(struct x86 *c, uint32_t n);

/* Enter vector `v` through the interrupt vector table, as INT does. */
void x86_interrupt(struct x86 *c, uint8_t v);

void x86_set_seg(struct x86 *c, int s, uint16_t v);

/* Little-endian access to the buffer, through the video window. */
uint8_t  x86_rd8(struct x86 *c, uint32_t lin);
uint16_t x86_rd16(struct x86 *c, uint32_t lin);
void     x86_wr8(struct x86 *c, uint32_t lin, uint8_t v);
void     x86_wr16(struct x86 *c, uint32_t lin, uint16_t v);

void x86_push16(struct x86 *c, uint16_t v);
uint16_t x86_pop16(struct x86 *c);

/* The kernel's own build of this, asked six questions at boot. */
void x86_selftest(void);

#endif
