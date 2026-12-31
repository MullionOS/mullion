/*
 * cdtest.com - MSCDEX over an ISO mounted with IMGMOUNT.
 *
 * Run from the MS-DOS Prompt with an ISO on a drive - IMGMOUNT X: FILE -
 * whose volume holds HELLO.TXT beginning "CD HELLO". It asks MSCDEX for
 * its drives, checks the first is a CD and the version, reads the
 * primary volume descriptor three ways - 1505h, 1508h and a READ LONG by
 * Red Book address through 1510h - asks the volume's size by IOCTL, opens
 * the file through DOS, finds the drive called remote by 4409h, and sends
 * the driver an IOCTL through its own strategy and interrupt entries.
 *
 * The exit code is the first step that went wrong, 0 for none.
 * Built by `make build/cdtest.com`.
 */
        .code16
        .text
        .globl  _start
_start:
        movw    $0x1500, %ax            /* 1: MSCDEX and its first drive    */
        xorw    %bx, %bx
        int     $0x2F
        movb    $1, %al
        testw   %bx, %bx
        jz      quit
        movw    %cx, drive

        movw    $0x150B, %ax            /* 2: a CD drive                    */
        movw    drive, %cx
        int     $0x2F
        cmpw    $0xADAD, %bx
        movb    $2, %bl
        jne     fail
        testw   %ax, %ax
        jz      fail

        movw    $0x150C, %ax            /* 3: version 2.21                  */
        int     $0x2F
        cmpw    $0x0215, %bx
        movb    $3, %bl
        jne     fail

        movw    %ds, %ax                /* 4: the VTOC's first, the PVD     */
        movw    %ax, %es
        movw    $0x1505, %ax
        movw    drive, %cx
        xorw    %dx, %dx
        movw    $buf, %bx
        int     $0x2F
        movb    $4, %bl
        jc      fail
        cmpw    $1, %ax
        jne     fail
        call    is_pvd
        movb    $4, %bl
        jne     fail

        movb    $0, buf+1               /* 5: sector 16 by absolute read    */
        movw    $0x1508, %ax
        movw    drive, %cx
        movw    $buf, %bx
        xorw    %si, %si
        movw    $16, %di
        movw    $1, %dx
        int     $0x2F
        movb    $5, %bl
        jc      fail
        call    is_pvd
        movb    $5, %bl
        jne     fail

        movb    $8, cb                  /* 6: the volume's size by IOCTL    */
        movb    $3, req+2
        movw    $cb, req+0x0E
        movw    %ds, req+0x10
        movw    $5, req+0x12
        movw    $0x1510, %ax
        movw    drive, %cx
        movw    $req, %bx
        int     $0x2F
        movb    $6, %bl
        cmpw    $0x0100, req+3
        jne     fail
        movw    cb+1, %ax
        orw     cb+3, %ax
        jz      fail

        movb    $0, buf+1               /* 7: READ LONG at 00:02:16         */
        movb    $128, req+2
        movw    $0, req+3
        movb    $1, req+0x0D            /*    Red Book                      */
        movw    $buf, req+0x0E
        movw    %ds, req+0x10
        movw    $1, req+0x12
        movw    $0x0210, req+0x14       /*    frame 16, second 2            */
        movw    $0x0000, req+0x16       /*    minute 0                      */
        movb    $0, req+0x18
        movw    $0x1510, %ax
        movw    drive, %cx
        movw    $req, %bx
        int     $0x2F
        movb    $7, %bl
        cmpw    $0x0100, req+3
        jne     fail
        call    is_pvd
        movb    $7, %bl
        jne     fail

        movb    drive, %al              /* 8: HELLO.TXT through DOS         */
        addb    $'A', %al
        movb    %al, path
        movw    $0x3D00, %ax
        movw    $path, %dx
        int     $0x21
        movb    $8, %bl
        jc      fail
        movw    %ax, %bx
        movb    $0x3F, %ah
        movw    $8, %cx
        movw    $buf, %dx
        int     $0x21
        pushf
        movb    $0x3E, %ah
        int     $0x21
        popf
        movb    $8, %bl
        jc      fail
        movw    $buf, %si
        movw    $hello, %di
        movw    $8, %cx
        repe cmpsb
        jne     fail

        movw    $0x4409, %ax            /* 9: a remote drive, as MSCDEX's   */
        movb    drive, %bl
        incb    %bl
        int     $0x21
        movb    $9, %bl
        testw   $0x1000, %dx
        jz      fail

        /* 10: the driver's own entries - its header from 1501h */
        movw    $0x1501, %ax
        movw    $list, %bx
        int     $0x2F
        movw    list+3, %es             /* the header's segment             */
        movw    list+1, %si             /*      and offset                  */
        movw    %es:6(%si), %ax         /* strategy                         */
        movw    %ax, strat
        movw    %es:8(%si), %ax         /* interrupt                        */
        movw    %ax, intr
        movw    %es, strat+2
        movw    %es, intr+2
        movb    $7, cb                  /*    IOCTL: the sector size        */
        movw    $0, cb+2
        movb    $3, req+2
        movb    $0, req+1
        movw    $0, req+3
        movw    $cb, req+0x0E
        movw    %ds, req+0x10
        movw    %ds, %ax
        movw    %ax, %es
        movw    $req, %bx
        lcall   *strat
        lcall   *intr
        movb    $10, %bl
        cmpw    $0x0100, req+3
        jne     fail
        cmpw    $2048, cb+2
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

/* ZF set when buf holds a primary volume descriptor: 01 "CD001". */
is_pvd: cmpb    $1, buf
        jne     1f
        movw    $buf+1, %si
        movw    $cd001, %di
        movw    %ds, %ax
        movw    %ax, %es
        movw    $5, %cx
        repe cmpsb
1:      ret

drive:  .word   0
strat:  .word   0, 0
intr:   .word   0, 0
path:   .ascii  "X:\\HELLO.TXT\0"
hello:  .ascii  "CD HELLO"
cd001:  .ascii  "CD001"
okmsg:  .ascii  "CDTEST OK\r\n$"
badmsg: .ascii  "CDTEST WRONG\r\n$"
cb:     .skip   16
req:    .skip   32
list:   .skip   40
        .balign 16
buf:    .skip   2048
