/*
 * test16.S - a 16-bit program, in the sense that matters.
 *
 * This is not an NE binary: that is milestone 7. It is a block of real
 * 16-bit code that the kernel gives a selector to and calls at ring 3, and
 * which calls back into the kernel through the generated thunks. If this
 * runs, the descriptor table, the tiling, the trampoline, the dispatch and
 * the thunk generation all work, and a loader has somewhere to load into.
 *
 * The far call targets are left as zeroes and patched by the kernel before
 * the call, which is exactly what an NE import fixup does. Each patch site
 * is the four bytes of the far call's operand: offset word then selector
 * word, following the 0x9A opcode.
 */

.code16
.section .win16test, "ax"

.global test16_base, test16_end, test16_entry
.global test16_fix_add, test16_fix_string, test16_fix_version

test16_base:

/*
 * WORD test16_entry(WORD seed)
 *
 * PASCAL, so the argument is at 6(bp) after the far call's return address
 * and the saved bp: [bp+0] saved bp, [bp+2] return offset, [bp+4] return
 * segment, [bp+6] the argument.
 */
test16_entry:
    pushw %bp
    movw  %sp, %bp
    pushw %bx
    pushw %si

    /*
     * DS is null on arrival: IRET nulls any segment register the new
     * privilege level may not use, and the kernel's data selector is one.
     * The code segment is execute/read, so it can double as the data
     * segment, which is how a real single-segment NE module starts too.
     */
    movw  %cs, %ax
    movw  %ax, %ds

    /* GETVERSION(), no arguments, returns DX:AX. */
    .byte 0x9A
test16_fix_version:
    .word 0, 0
    movw  %ax, %si                  /* keep the low word */

    /* TESTADD(seed, 1000), pushed left to right. */
    pushw 6(%bp)
    pushw $1000
    .byte 0x9A
test16_fix_add:
    .word 0, 0
    movw  %ax, %bx                  /* the sum */

    /*
     * TESTSTRING(far pointer to our own message).
     *
     * The offset has to be relative to the segment base, not the address
     * the linker put the byte at: this block is linked somewhere above 1MB
     * and the selector's base is subtracted back out. Pushing the bare
     * symbol would push the low 16 bits of a flat address and point the
     * far pointer at nothing.
     */
    pushw %ds
    pushw $(test16_message - test16_base)
    .byte 0x9A
test16_fix_string:
    .word 0, 0
    /* AX is the length; fold it in so the result depends on every call. */
    addw  %ax, %bx

    movw  %bx, %ax
    movw  %si, %dx                  /* DX:AX = version:result */

    popw  %si
    popw  %bx
    popw  %bp
    lret  $2                        /* PASCAL: callee clears the argument */

test16_message:
    .asciz "hello from 16-bit protected mode"

.align 2
test16_end:
