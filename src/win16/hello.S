/*
 * hello.S - a real Win16 program, in the parts that matter.
 *
 * This is the payload of the NE that tools/mkexe.py builds and that the
 * in-kernel loader loads. Unlike the synthetic module mkne.py produces for
 * the dumper, every byte here is executed, so the loader has to get the
 * relocations exactly right rather than merely parse them.
 *
 * The four patch sites below are deliberately one of each kind the loader
 * has to handle:
 *
 *   fix_dgroup   SELECTOR, INTERNAL     the module's own data segment
 *   fix_add1     FAR_ADDR, IMPORTORDINAL   chained to fix_add2
 *   fix_add2                               the second link of that chain
 *   fix_string   FAR_ADDR, IMPORTNAME   resolved by name, not by number
 *
 * The two calls to the same import share one relocation record threaded
 * through the segment image, which is the fixup chain CLAUDE.md warns about
 * and the thing most likely to be got wrong.
 */

.code16
.section .text

.global _start
.global fix_dgroup, fix_add1, fix_add2, fix_string, hello_end
.global fix_movable, hello_helper
.global fix_fp_ld, fix_fp_es, fix_fp_div, fix_fp_mul, fix_fp_st, fix_fp_wait

_start:
    pushw %bp
    movw  %sp, %bp
    pushw %bx

    /*
     * mov ax, DGROUP. The immediate is the patch site: the loader writes
     * the data segment's selector into it, which is how a module learns
     * its own data selector when nothing hands it one.
     */
    .byte 0xB8
fix_dgroup:
    .word 0
    movw  %ax, %ds

    /* TESTADD(100, 200), PASCAL so pushed left to right. */
    pushw $100
    pushw $200
    .byte 0x9A
fix_add1:
    .word 0, 0
    movw  %ax, %bx                  /* 300 */

    /* TESTADD(bx, 44), the same import again through the same chain. */
    pushw %bx
    pushw $44
    .byte 0x9A
fix_add2:
    .word 0, 0
    movw  %ax, %bx                  /* 344 */

    /*
     * TESTSTRING(DGROUP:0). The message is laid down at offset 0 of the
     * data segment by mkexe.py, so the far pointer is the selector we were
     * just given and a zero offset.
     */
    pushw %ds
    pushw $0
    .byte 0x9A
fix_string:
    .word 0, 0
    addw  %ax, %bx

    /*
     * A CALL THROUGH A MOVABLE ENTRY, milestone 16.3.
     *
     * This far call names an ENTRY TABLE ORDINAL rather than a segment
     * and an offset: the relocation says "segment 0xFF, ordinal 2", and
     * the loader has to walk the entry table to find out where ordinal 2
     * currently is. Everything else in this module is patched from a
     * segment number the record carries directly.
     *
     * The value it returns is folded into the total, so a loader that
     * walks the bundles wrongly does not fail visibly - it calls
     * somewhere else in this segment and the arithmetic comes out wrong,
     * which is exactly the failure shape a misparsed table produces.
     */
    .byte 0x9A
fix_movable:
    .word 0, 0
    addw  %ax, %bx

    /*
     * REAL ARITHMETIC ON THE COPROCESSOR, BEHIND OS FIXUPS THE LOADER
     * MUST LEAVE ALONE. Milestone 16.11, and it is here for exactly the
     * reason 16.3 put a movable entry in this module: CALC.EXE has 349 of
     * these and does not run, so resolving them proves nothing about
     * whether the loader did the RIGHT thing with them.
     *
     * Each site below is two bytes the loader is invited to replace with
     * a software interrupt into an 80x87 emulator, and on a machine with
     * a coprocessor the correct replacement is none. A loader that
     * writes anything at all destroys the instruction and the answer
     * comes out wrong - which is the whole point, because "the answer
     * comes out wrong" is the only symptom a mistake in floating point
     * ever produces.
     *
     * The sum is chosen so that no other kind of arithmetic reaches it:
     *
     *      355 / 113 * 10000, rounded to nearest  =  31416
     *
     * Integer division would give 3 and then 30000. Truncation instead
     * of round-to-nearest would give 31415. A control word left at
     * single precision would give something else again. So the value
     * checks the instructions, the rounding mode AND the precision that
     * `cpu.c` sets with FNINIT, rather than merely that an FPU answered.
     *
     * Three of the six fixup kinds are exercised, and they are the three
     * that are 1173 of the 1204 sites the shipped distribution contains:
     * FIDRQQ, a plain instruction; FIERQQ, one behind an ES override;
     * and FIWRQQ, a wait of its own with the NOP that leaves room for
     * the INT that is not going to be written.
     */
    pushw %ds
    popw  %es                       /* so the ES override reaches DGROUP */

fix_fp_ld:
    .byte 0x9B, 0xDF, 0x06          /* FWAIT; FILD  WORD PTR [355] */
    .word 0x20
fix_fp_es:
    .byte 0x9B, 0x26, 0xDF, 0x06    /* FWAIT; ES: FILD WORD PTR [113] */
    .word 0x22
fix_fp_div:
    .byte 0x9B, 0xDE, 0xF9          /* FWAIT; FDIVP ST(1),ST */
fix_fp_mul:
    .byte 0x9B, 0xDE, 0x0E          /* FWAIT; FIMUL WORD PTR [10000] */
    .word 0x24
fix_fp_st:
    .byte 0x9B, 0xDF, 0x1E          /* FWAIT; FISTP WORD PTR [result] */
    .word 0x26
fix_fp_wait:
    .byte 0x90, 0x9B                /* NOP; FWAIT - the store has landed */

    addw  0x26, %bx                 /* 31416, if every one of them ran */

    movw  %bx, %ax
    xorw  %dx, %dx
    popw  %bx
    popw  %bp
    lret

/*
 * Reached only through the entry table. Returns 256, which is not a
 * value any other path in this module can produce.
 */
hello_helper:
    movw  $256, %ax
    lret

hello_end:
