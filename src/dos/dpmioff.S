/*
 * dpmioff.com - a 32-bit DPMI client's INT 21h with offsets past 64K.
 *
 * Under the MS-DOS extensions a 32-bit client hands DOS a selector and a
 * 32-bit offset: DS:EDX, ES:EDI. This enters the interpreter's DPMI host
 * as a 32-bit client, makes a 128K block with a selector over it, and
 * creates, writes, reads back and deletes a file through buffers at
 * offsets 10000h and up - whose low sixteen bits name a different place,
 * which a host reading DX alone would use instead.
 *
 * The exit code says how far it got: 0 is every step right.
 *
 * Built by `make build/dpmioff.com`; run at the MS-DOS Prompt from any
 * writable volume of ours.
 */
        .code16
        .text
        .globl  _start
_start:
        movw    $stack_top, %sp

        /* Give back all but this program's 4K, so the host's data fits. */
        movw    $0x4A00, %ax
        movw    $0x100, %bx
        int     $0x21
        movb    $1, %al
        jc      quit

        movw    $0x1687, %ax            /* is there a DPMI host?          */
        int     $0x2F
        testw   %ax, %ax
        movb    $2, %al
        jnz     quit
        movw    %di, entry
        movw    %es, entry+2
        movw    %si, %bx                /* the host's data, in paragraphs */
        movb    $0x48, %ah
        int     $0x21
        movb    $3, %al
        jc      quit
        movw    %ax, %es

        movw    $1, %ax                 /* as a 32-bit client              */
        lcall   *entry
        movb    $4, %al
        jc      quit

        /* Protected mode, still in this 16-bit code segment; DS is ours. */
        movw    $0x0501, %ax            /* 128K                            */
        movw    $0x0002, %bx
        xorw    %cx, %cx
        int     $0x31
        movb    $5, %al
        jc      quit
        movw    %bx, lin+2
        movw    %cx, lin

        xorw    %ax, %ax                /* one descriptor                  */
        movw    $1, %cx
        int     $0x31
        movw    %ax, bufsel
        movb    $6, %al
        jc      quit

        movw    $0x0007, %ax            /* its base, the block             */
        movw    bufsel, %bx
        movw    lin+2, %cx
        movw    lin, %dx
        int     $0x31
        movb    $7, %al
        jc      quit
        movw    $0x0008, %ax            /* and its limit, 128K             */
        movw    bufsel, %bx
        movw    $0x0001, %cx
        movw    $0xFFFF, %dx
        int     $0x31
        movb    $8, %al
        jc      quit

        /* 55h over the first 64K, a pattern at 10000h, nought at 10800h,
           and the file's name at 10400h. */
        movw    bufsel, %es
        cld
        xorl    %edi, %edi
        movl    $0x10000, %ecx
        movb    $0x55, %al
        addr32 rep stosb
        movl    $0x10000, %edi
        movl    $512, %ecx
        xorb    %al, %al
1:      movb    %al, %es:(%edi)
        addb    $7, %al
        incl    %edi
        loopl   1b
        movl    $0x10800, %edi
        movl    $512, %ecx
        xorb    %al, %al
        addr32 rep stosb
        movl    $0x10400, %edi
        movl    $name, %esi
        movl    $name_end - name, %ecx
        addr32 rep movsb

        /* Every offset from here is past 64K, and its high half matters. */
        movw    %ds, %bp                /* this program's data             */
        movw    bufsel, %ds

        movb    $0x3C, %ah              /* create                          */
        xorw    %cx, %cx
        movl    $0x10400, %edx
        int     $0x21
        movb    $9, %bl
        jc      fail
        movw    %ax, %si
        movw    %si, %bx                /* write 512 bytes from 10000h     */
        movb    $0x40, %ah
        movw    $512, %cx
        movl    $0x10000, %edx
        int     $0x21
        movb    $10, %bl
        jc      fail
        cmpw    $512, %ax
        jne     fail
        movw    %si, %bx
        movb    $0x3E, %ah
        int     $0x21

        movw    $0x3D00, %ax            /* open again                      */
        movl    $0x10400, %edx
        int     $0x21
        movb    $11, %bl
        jc      fail
        movw    %ax, %si
        movw    %si, %bx                /* read it to 10800h               */
        movb    $0x3F, %ah
        movw    $512, %cx
        movl    $0x10800, %edx
        int     $0x21
        movb    $12, %bl
        jc      fail
        cmpw    $512, %ax
        jne     fail
        movw    %si, %bx
        movb    $0x3E, %ah
        int     $0x21
        movb    $0x41, %ah              /* and delete it                   */
        movl    $0x10400, %edx
        int     $0x21
        movb    $13, %bl
        jc      fail

        /* What was read is what was written, and the low 64K untouched. */
        movl    $0x10000, %esi
        movl    $0x10800, %edi
        movw    %ds, %ax
        movw    %ax, %es
        movl    $512, %ecx
        addr32 repe cmpsb
        movb    $14, %bl
        jne     fail
        movl    $0x0800, %esi
        movl    $512, %ecx
2:      movb    (%esi), %al
        incl    %esi
        cmpb    $0x55, %al
        movb    $15, %bl
        jne     fail
        loopl   2b

        movw    %bp, %ds
        movb    $0x09, %ah
        movl    $okmsg, %edx
        int     $0x21
        xorb    %al, %al
        jmp     quit

fail:   movw    %bp, %ds
        movb    $0x09, %ah
        movl    $badmsg, %edx
        int     $0x21
        movb    %bl, %al
quit:   movb    $0x4C, %ah
        int     $0x21

entry:  .word   0, 0
lin:    .word   0, 0
bufsel: .word   0
name:   .ascii  "DPMIOFF.TMP\0"
name_end:
okmsg:  .ascii  "DPMIOFF OK\r\n$"
badmsg: .ascii  "DPMIOFF WRONG\r\n$"
        .balign 2
        .skip   512
stack_top:
