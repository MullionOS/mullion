/*
 * emstest.com - the interpreter's EMS driver, from a program's side.
 *
 * Found the two ways programs looked - EMMXXXX0 ten bytes into INT 67h's
 * segment, and a device of that name opened through DOS - then eight
 * pages allocated, two of them mapped in turn at one physical page with
 * a different byte written through each, and the first mapped back to
 * find its byte kept; four mapped at once with 50h; sixteen bytes moved
 * into a handle's page with 57h and found there through the frame; the
 * handle grown to sixteen pages with its data kept; and freed.
 *
 * The exit code is the first step that went wrong, 0 for none.
 * Built by `make build/emstest.com`.
 */
        .code16
        .text
        .globl  _start
_start:
        movw    $0x3567, %ax            /* 1: the name in INT 67h's segment */
        int     $0x21
        movw    $10, %di
        movw    $emm, %si
        movw    $8, %cx
        cld
        repe cmpsb
        movb    $1, %al
        jne     quit

        movw    $0x3D00, %ax            /* 2: the device opens, a device   */
        movw    $emm, %dx
        int     $0x21
        movb    $2, %bl
        jc      fail
        movw    %ax, %bx
        movw    $0x4400, %ax
        int     $0x21
        movb    $2, %bl
        jc      fail
        testb   $0x80, %dl
        jz      fail
        movb    $0x3E, %ah
        int     $0x21

        movb    $0x40, %ah              /* 3: status, frame, version        */
        int     $0x67
        movb    $3, %bl
        testb   %ah, %ah
        jnz     fail
        movb    $0x41, %ah
        int     $0x67
        testb   %ah, %ah
        jnz     fail
        movw    %bx, frame
        movb    $0x46, %ah
        int     $0x67
        movb    $3, %bl
        cmpb    $0x40, %al
        jne     fail

        movb    $0x43, %ah              /* 4: eight pages                   */
        movw    $8, %bx
        int     $0x67
        movb    $4, %bl
        testb   %ah, %ah
        jnz     fail
        movw    %dx, handle

        /* 5: page 0 at physical 0, A0h through it; page 1 there, A1h;
           page 0 back - its A0h kept. */
        movw    $0x4400, %ax
        xorw    %bx, %bx
        movw    handle, %dx
        int     $0x67
        movb    $5, %bl
        testb   %ah, %ah
        jnz     fail
        movw    frame, %es
        movb    $0xA0, %es:0x100
        movw    $0x4400, %ax
        movw    $1, %bx
        movw    handle, %dx
        int     $0x67
        movb    $5, %bl
        testb   %ah, %ah
        jnz     fail
        cmpb    $0x00, %es:0x100        /* a fresh page is nought           */
        jne     fail
        movb    $0xA1, %es:0x100
        movw    $0x4400, %ax
        xorw    %bx, %bx
        movw    handle, %dx
        int     $0x67
        movb    $5, %bl
        cmpb    $0xA0, %es:0x100
        jne     fail

        /* 6: pages 1, 2 at physical 1, 2 with 50h; page 1's A1h at 4100h */
        movw    $0x5000, %ax
        movw    $2, %cx
        movw    handle, %dx
        movw    $multi, %si
        int     $0x67
        movb    $6, %bl
        testb   %ah, %ah
        jnz     fail
        cmpb    $0xA1, %es:0x4100
        jne     fail
        cmpb    $0xA0, %es:0x100
        jne     fail

        /* 7: sixteen bytes moved into page 5 at 20h with 57h, read back
           through physical 3 */
        movw    handle, %ax
        movw    %ax, mvdh
        movw    %ds, %ax
        movw    %ax, mvseg
        movw    $0x5700, %ax
        movw    $move, %si
        int     $0x67
        movb    $7, %bl
        testb   %ah, %ah
        jnz     fail
        movw    $0x4403, %ax
        movw    $5, %bx
        movw    handle, %dx
        int     $0x67
        movb    $7, %bl
        testb   %ah, %ah
        jnz     fail
        movw    $0xC020, %di
        movw    $emm, %si
        movw    $8, %cx
        repe cmpsb
        jne     fail

        /* 8: grown to sixteen pages, page 0's A0h kept, page 12 mappable */
        movb    $0x51, %ah
        movw    $16, %bx
        movw    handle, %dx
        int     $0x67
        movb    $8, %bl
        testb   %ah, %ah
        jnz     fail
        cmpb    $0xA0, %es:0x100
        jne     fail
        movw    $0x4402, %ax
        movw    $12, %bx
        movw    handle, %dx
        int     $0x67
        movb    $8, %bl
        testb   %ah, %ah
        jnz     fail
        movw    $0x4402, %ax            /* 9: page 16 is past the end      */
        movw    $16, %bx
        movw    handle, %dx
        int     $0x67
        movb    $9, %bl
        cmpb    $0x8A, %ah
        jne     fail

        movb    $0x45, %ah              /* 10: freed                       */
        movw    handle, %dx
        int     $0x67
        movb    $10, %bl
        testb   %ah, %ah
        jnz     fail
        movb    $0x4C, %ah              /* 11: and gone                    */
        movw    handle, %dx
        int     $0x67
        movb    $11, %bl
        cmpb    $0x83, %ah
        jne     fail

        movb    $0x09, %ah
        movw    $okmsg, %dx
        int     $0x21
        xorb    %al, %al
        jmp     quit
fail:   movb    $0x09, %ah
        movw    $badmsg, %dx
        int     $0x21
        movb    %bl, %al
quit:   movb    $0x4C, %ah
        int     $0x21

emm:    .ascii  "EMMXXXX0\0"
        .ascii  "........"
frame:  .word   0
handle: .word   0
multi:  .word   1, 1, 2, 2          /* logical, physical                   */
move:   .long   16                  /* length                              */
        .byte   0                   /* source: conventional                */
        .word   0                   /*   handle                            */
        .word   emm                 /*   offset                            */
mvseg:  .word   0                   /*   segment                           */
        .byte   1                   /* destination: expanded               */
mvdh:   .word   0                   /*   handle                            */
        .word   0x20                /*   offset                            */
        .word   5                   /*   logical page                      */
okmsg:  .ascii  "EMSTEST OK\r\n$"
badmsg: .ascii  "EMSTEST WRONG\r\n$"
