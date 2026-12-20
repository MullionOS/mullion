/*
 * seh32.S - a Win32s program's structured exception handling, the half
 * that runs in the program.
 *
 * An exception is dispatched the way Windows NT dispatches one: the
 * kernel builds an EXCEPTION_RECORD and a CONTEXT on the program's own
 * stack and resumes the program HERE, and this walks the handler chain
 * at FS:[0] calling each handler in the program's own code. A handler
 * that recovers by unwinding and jumping to its own code - which is what
 * __except does - therefore leaves nothing of the kernel behind, which a
 * dispatch run from the kernel, through w32_call, would have.
 *
 * It is DATA to the kernel: win32.c copies it into each program's region
 * at start, so everything in it is position independent - relative
 * jumps and calls, FS, and the stack. It reaches the kernel through
 * `int 30h` with two indexes of its own, its argument the stack pointer:
 *
 *   SEH_CONTINUE    [esp] = record, [esp+4] = context: resume the program
 *                   with the context's registers
 *   SEH_UNHANDLED   the same pair: no handler took it - the program's
 *                   top-level filter is asked, and then the program ends
 *
 * The layouts are the published Win32 ones: an EXCEPTION_REGISTRATION is
 * the previous record and the handler; a handler is cdecl, called with
 * the record, the registration, the context and a dispatcher context,
 * and answers 0 to continue execution or 1 to go on searching.
 *
 * And a w32_call puts a BOUNDARY record on the chain, whose handler is
 * seh32_boundary: the dispatch stops there as though no handler had been
 * found, because a handler beyond it is outside a call the kernel is in
 * the middle of, and jumping to it would leave that call for ever.
 */

#define SEH_CONTINUE  0x7F000001
#define SEH_UNHANDLED 0x7F000002

        .section .rodata.seh32, "a"
        .code32
        .globl seh32_start, seh32_end
        .globl seh32_dispatch, seh32_unwind, seh32_boundary

seh32_start:

/* Entered with ESP at [record][context]; nothing to return to. */
seh32_dispatch:
        cld
        movl    0(%esp), %ebx           /* the record  */
        movl    4(%esp), %esi           /* the context */
        subl    $8, %esp                /* a dispatcher context, unused */
        movl    %esp, %ebp
        movl    %fs:0, %edi
1:      cmpl    $-1, %edi
        je      9f
        call    valid
        jc      9f
        call    is_boundary
        jz      9f
        pushl   %ebp
        pushl   %esi
        pushl   %edi
        pushl   %ebx
        call    *4(%edi)
        addl    $16, %esp
        testl   %eax, %eax
        jz      5f                      /* ExceptionContinueExecution */
        movl    0(%edi), %edi           /* anything else: search on */
        jmp     1b
5:      pushl   %esi
        pushl   %ebx
        movl    $SEH_CONTINUE, %eax
        int     $0x30
        hlt
9:      pushl   %esi
        pushl   %ebx
        movl    $SEH_UNHANDLED, %eax
        int     $0x30
        hlt

/*
 * RtlUnwind(TargetFrame, TargetIp, ExceptionRecord, ReturnValue),
 * stdcall: every handler from FS:[0] down to TargetFrame is called again
 * with EXCEPTION_UNWINDING set, and taken off the chain; TargetFrame
 * itself is not called. With no record one is made, STATUS_UNWIND; with
 * no target the unwind is to the end of the chain, EXCEPTION_EXIT_UNWIND.
 * It returns ReturnValue to its caller, which is the address MSVC's
 * runtime passes as TargetIp - the instruction after the call.
 */
seh32_unwind:
        pushl   %ebp
        movl    %esp, %ebp
        pushl   %ebx
        pushl   %esi
        pushl   %edi
        subl    $(80 + 0x2CC + 8), %esp /* record, context, dispatcher's */
        cld
        movl    16(%ebp), %ebx
        testl   %ebx, %ebx
        jnz     1f
        movl    %esp, %ebx              /* a record of our own */
        movl    $0xC0000027, 0(%ebx)    /* STATUS_UNWIND */
        movl    $0, 4(%ebx)
        movl    $0, 8(%ebx)
        movl    4(%ebp), %eax
        movl    %eax, 12(%ebx)
        movl    $0, 16(%ebx)
1:      orl     $2, 4(%ebx)             /* EXCEPTION_UNWINDING */
        cmpl    $0, 8(%ebp)
        jnz     2f
        orl     $4, 4(%ebx)             /* EXCEPTION_EXIT_UNWIND */
2:      leal    80(%esp), %esi          /* a context nobody reads */
        movl    %fs:0, %edi
3:      cmpl    $-1, %edi
        je      9f
        cmpl    8(%ebp), %edi
        je      9f
        call    valid
        jc      9f
        call    is_boundary
        jz      9f
        leal    (80 + 0x2CC)(%esp), %eax
        pushl   %eax
        pushl   %esi
        pushl   %edi
        pushl   %ebx
        call    *4(%edi)
        addl    $16, %esp
        movl    0(%edi), %edi           /* off the chain */
        movl    %edi, %fs:0
        jmp     3b
9:      movl    20(%ebp), %eax
        leal    -12(%ebp), %esp
        popl    %edi
        popl    %esi
        popl    %ebx
        popl    %ebp
        ret     $16

/* The boundary's handler, should anything call it: search on. */
seh32_boundary:
        movl    $1, %eax
        ret

/* ZF set when the record at EDI is a boundary. EAX is spoiled. */
is_boundary:
        call    1f
1:      popl    %eax
        addl    $(seh32_boundary - 1b), %eax
        cmpl    %eax, 4(%edi)
        ret

/* CF set unless the record at EDI is aligned and on the stack, whose
   extent the thread information block names. */
valid:
        testl   $3, %edi
        jnz     8f
        cmpl    %fs:8, %edi             /* the stack's limit */
        jb      8f
        leal    8(%edi), %eax
        cmpl    %fs:4, %eax             /* and its base */
        ja      8f
        clc
        ret
8:      stc
        ret

seh32_end:
