/*
 * gfxtext.com - BIOS text in a graphics mode, and the mouse pointer.
 *
 * Three screens, a key between each: mode 13h, mode 12h and the text
 * mode, each with a line written through INT 10h AH=0Eh in yellow, one
 * through DOS, a row of AH=09h characters in red and one XORed, and the
 * driver's pointer shown in the middle of the screen. A screenshot of
 * each is the check; there is nothing to compare by arithmetic that the
 * picture does not show better.
 *
 * Built by `make build/gfxtext.com`.
 */
        .code16
        .text
        .globl  _start
_start:
        movw    $0x13, %ax
        call    screen
        movw    $0x12, %ax
        call    screen
        movw    $0x03, %ax
        call    screen
        movw    $0x4C00, %ax
        int     $0x21

/* One screen: the mode in AX, then wait for a key. */
screen: int     $0x10
        movb    $0x02, %ah              /* cursor to row 1, column 1   */
        xorb    %bh, %bh
        movw    $0x0101, %dx
        int     $0x10
        movw    $title, %si
1:      lodsb
        testb   %al, %al
        jz      2f
        movb    $0x0E, %ah
        movw    $0x000E, %bx            /* yellow                      */
        int     $0x10
        jmp     1b
2:      movb    $0x09, %ah              /* and a line through DOS      */
        movw    $dosmsg, %dx
        int     $0x21
        movb    $0x02, %ah              /* row 4, column 1             */
        xorb    %bh, %bh
        movw    $0x0401, %dx
        int     $0x10
        movw    $0x0958, %ax            /* ten red X                   */
        movw    $0x000C, %bx
        movw    $10, %cx
        int     $0x10
        movb    $0x02, %ah              /* row 5: ten XORed            */
        movw    $0x0501, %dx
        int     $0x10
        movw    $0x09DB, %ax
        movw    $0x0089, %bx
        movw    $10, %cx
        int     $0x10

        xorw    %ax, %ax                /* the mouse: reset, show, centre */
        int     $0x33
        movw    $1, %ax
        int     $0x33
        movw    $4, %ax
        movw    $320, %cx
        movw    $96, %dx
        int     $0x33

        xorb    %ah, %ah                /* a key                       */
        int     $0x16
        ret

title:  .ascii  "BIOS TEXT, Mullion\0"
dosmsg: .ascii  "\r\n through DOS too\r\n$"
