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
/* IOPL reads as 3 and a POPF or IRET does not change it, as for a program
   in V86 mode under a host - which is what this machine is: it offers DPMI
   and will not let a real-mode program take the processor into protected
   mode itself. DOS/32A tells real mode from V86 by whether it can clear
   IOPL, and in real mode it switches modes on its own. */
#define X86_IOPL 0x3000u

/* The size of the memory buffer: a megabyte, and the 64K above it that a
   segment of 0xFFFF reaches when A20 is on - plus slack for a word read
   at the very last byte. */
#define X86_MEM (0x110000u + 16)

/* What kind of event pmint() is handed: an INT the program executed, an
   interrupt from a device, or a fault of the program's own. */
enum { X86_SOFT, X86_HARD, X86_FAULT };

struct x86 {
    uint32_t r[8];              /* EAX ECX EDX EBX ESP EBP ESI EDI        */
    uint16_t sr[6];             /* ES CS SS DS FS GS                      */
    uint32_t base[6];           /* sr << 4, or the descriptor's base      */
    uint8_t  big[6];            /* the descriptor's D/B bit               */
    uint32_t ip;
    uint32_t fl;
    uint8_t *mem;               /* memsz bytes                            */
    uint32_t memsz;             /* X86_MEM when left at nought            */
    uint32_t amask;             /* 0xFFFFF while A20 is off               */
    uint32_t ipmask, spmask;    /* 0xFFFF, or all ones for a 32-bit CS/SS */

    /* Protected mode, for a DPMI client - see x86.c. A selector is looked
       up through desc(), which answers -1 for one that is not there and 1
       for one marked not present, and
       an interrupt or fault is the machine's to enter through pmint(). */
    int      pm;
    int    (*desc)(void *ctx, uint16_t sel, uint32_t *base, uint32_t *limit,
                   int *big, uint8_t *acc);
    void   (*pmint)(void *ctx, struct x86 *c, int v, int kind, uint32_t err);
    uint32_t start;             /* EIP of the instruction being run       */
    uint32_t start_sp;          /* and ESP before it                      */
    int      rmroute;           /* device interrupts in real mode go to
                                   pmint() as well, for a client's own   */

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

    /* CR0's MP, EM, TS and NE, which a DPMI client running where DOS/4GW
       ran it may set - PE is pm's. EM makes an x87 instruction #NM, for
       the program's own emulator, as a 386 with no coprocessor did. */
    uint32_t cr0;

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

/* Load a segment register: seg << 4 in real mode, the descriptor in
   protected mode. Answers what desc() did when it refused - -1 for a
   selector that is not there, 1 for a segment marked not present - and
   leaves the register as it was. */
int x86_set_seg(struct x86 *c, int s, uint16_t v);

/* A fault of the program's own at the instruction being run, which in
   protected mode is the machine's to enter. */
void x86_fault(struct x86 *c, int v, uint32_t err);

/* Little-endian access to the buffer, through the video window. */
uint8_t  x86_rd8(struct x86 *c, uint32_t lin);
uint16_t x86_rd16(struct x86 *c, uint32_t lin);
void     x86_wr8(struct x86 *c, uint32_t lin, uint8_t v);
void     x86_wr16(struct x86 *c, uint32_t lin, uint16_t v);

void x86_push16(struct x86 *c, uint16_t v);
uint16_t x86_pop16(struct x86 *c);
void x86_push32(struct x86 *c, uint32_t v);
uint32_t x86_pop32(struct x86 *c);

/* The kernel's own build of this, asked six questions at boot. */
void x86_selftest(void);

#endif
