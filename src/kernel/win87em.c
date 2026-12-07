/*
 * win87em.c - WIN87EM, which is the coprocessor library and not only the
 * emulator.
 *
 * Milestone 16.11. One entry point, `__FPMATH` at ordinal 1, and it is the
 * last thing standing between this kernel and CALC.EXE: seven of the
 * binaries the 3.11 distribution shipped import it and every one of them
 * imports nothing else from the module.
 *
 * **THE ARITHMETIC DOES NOT COME THROUGH HERE**, which is the thing to
 * understand before reading any of it. A 1993 compiler emitted every
 * floating-point operation as a short far-callable stub holding the real
 * coprocessor instruction, and `neload.c` leaves those exactly as the
 * linker wrote them - see `os_fixup` there. So a program's sums are done
 * by the processor's own x87 and never reach this file. What reaches
 * this file is the housekeeping around them: start the math package,
 * shut it down, tell it where to report an error.
 *
 * **THE INTERFACE, WHICH WAS MEASURED RATHER THAN REMEMBERED.** It is
 * not a PASCAL entry point and takes nothing on the stack:
 *
 *      far call, BX = a function code
 *                DX:AX = a 32-bit argument, when the code takes one
 *      returns   DX:AX = the result, CF = a status, clear for success
 *
 * and the real module's own dispatcher bounds the code at twelve and
 * answers DX:AX = -1 for anything above it. The call sites in CALC.EXE
 * were disassembled to get that: `MOV BX,3 / CALL DWORD PTR [vector]`,
 * with the vector a far pointer the loader writes into the program's own
 * data segment.
 *
 * **WHAT IS HONEST HERE AND WHAT IS NOT.** Four codes are used by the
 * only binaries available to observe - 0, 2, 3 and 11 - and their ROLES
 * are inferred from what the calling code does around them, which is a
 * weaker thing than knowing. So the three that can be answered without
 * inventing anything are answered, and **every code is logged the first
 * time it is asked for**, which is the `win16name.c` idiom: name what a
 * program wanted rather than leaving a silence. A code this file does
 * not implement gets the answer the real dispatcher gives an unknown
 * one, which is a documented-by-construction refusal rather than a guess
 * at a meaning.
 *
 * The argument is deliberately not read. It arrives in DX:AX and the
 * generated thunk loads AX with the dispatch index before trapping, so
 * half of it is gone by the time this runs. That costs nothing, because
 * in every observed call the argument is a far pointer to an error
 * handler and **this kernel will never call one**: `cpu.c` leaves every
 * x87 exception masked, which is the 1993 default, so there is no error
 * to report. Recording half a pointer we would never use would be worse
 * than saying so.
 */

#include "win16.h"
#include "serial.h"

/*
 * The codes, named by what the calling code does around each one rather
 * than by any authority, which is why the names are lower case and the
 * log prints the number as well.
 */
#define FPM_INIT       0        /* before anything; CF is what is checked */
#define FPM_TERMINATE  2        /* on the way out, beside the DOS exit */
#define FPM_SETERROR   3        /* hands over a far pointer, result unused */

#define FPM_MAX       12        /* the real dispatcher's own bound */

static uint16_t g_asked;        /* one bit per code, so each logs once */

static void note(int code, const char *what)
{
    if (code <= FPM_MAX && (g_asked & (uint16_t)(1u << code))) return;
    if (code <= FPM_MAX) g_asked |= (uint16_t)(1u << code);

    kprintf("fp: __FPMATH(%d) - %s\n", code, what);
}

/*
 * CF is the status and it is clear for success. It is worth saying why
 * clearing it is safe even for a code this file refuses: the real
 * dispatcher reaches its unknown-code path through `OR AX,0FFFFh`, and
 * OR clears the carry, so a caller that checks CF after an unrecognised
 * request already sees it clear on a real Windows. Answering the same
 * way is matching observed behaviour rather than choosing a convention.
 */
static void answer(struct regs *r, uint32_t dxax)
{
    r->rax = dxax & 0xFFFF;
    r->rdx = (dxax >> 16) & 0xFFFF;
    r->rflags &= ~(uint64_t)0x1;        /* CF clear: the call succeeded */
}

void Win16FPMath(struct regs *r)
{
    int code = (int)(r->rbx & 0xFFFF);

    switch (code) {
    case FPM_INIT:
        /*
         * There is a real coprocessor, it was put in a known state by
         * `cpu.c` before any Win16 module loaded, and its state is saved
         * and restored on every context switch. So the true answer to
         * "start the math package" is that it is already started.
         */
        note(code, "initialise; there is a real x87 and it is ready");
        answer(r, 0);
        return;

    case FPM_TERMINATE:
        note(code, "terminate; nothing to take down");
        answer(r, 0);
        return;

    case FPM_SETERROR:
        /*
         * A far pointer to an error handler, accepted and never called.
         * That is a REAL DIFFERENCE rather than a stub: with every x87
         * exception masked, an overflow produces an infinity and a
         * division by zero produces one too, exactly as a 1993 program
         * with the default control word would have seen - and neither
         * one calls anybody back. A program that unmasks an exception
         * itself gets #MF on vector 16, which ends its task.
         */
        note(code, "error handler registered, and never called: every "
                   "x87 exception here is masked");
        answer(r, 0);
        return;

    default:
        /*
         * Not implemented, said out loud. If a program turns out to need
         * one of these the log names it, which is the whole point of the
         * measurement loop this project runs on - the alternative is a
         * wrong answer nobody can trace.
         */
        note(code, "not implemented, answered as an unknown code");
        answer(r, 0xFFFFFFFFul);
        return;
    }
}
