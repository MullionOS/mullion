# Selectors and the 16 to 32 bit boundary

## LDT descriptors

One LDT descriptor lives in the GDT; `LLDT` loads it. After that, allocating
a selector means writing an 8-byte descriptor.

```c
static void ldt_set(int index, uint32_t base, uint32_t limit, int code)
{
    uint64_t d = 0;
    d |= (uint64_t)(limit & 0xFFFF);
    d |= (uint64_t)(base  & 0xFFFF) << 16;
    d |= (uint64_t)((base >> 16) & 0xFF) << 32;
    d |= (uint64_t)(code ? 0xFA : 0xF2) << 40;   /* P=1 DPL=3 S=1, r/x or r/w */
    d |= (uint64_t)((limit >> 16) & 0x0F) << 48; /* G=0, D/B=0 -> 16-bit      */
    d |= (uint64_t)((base >> 24) & 0xFF) << 56;
    ldt[index] = d;
}

#define SEL(i) (((i) << 3) | 0x07)   /* TI=1 (LDT), RPL=3 */
```

That `| 0x07` is why every Win16 selector in a debugger ends in 7 or F.

Two rules worth writing on the wall:

- D/B must be 0 on code descriptors. Otherwise 16-bit instructions decode as
  32-bit and the first one executed is nonsense.
- Allocate in 64K tiles from the start. A `GlobalAlloc` larger than 64K needs
  consecutive descriptors each covering the next 64K of the same allocation,
  and retrofitting that is far worse than building it in.

## Calling into 16-bit code and back

Every import fixup resolves to a generated thunk in a 16-bit code segment:

```asm
thunk_0142:  mov  ax, 0142h        ; API ordinal
             jmp  far ptr dispatch16
```

`dispatch16` saves the 16-bit context, far-jumps to a 32-bit code selector,
and lands in C with the caller's SS:SP available. The ordinal indexes a
table giving the handler and the argument byte count.

PASCAL convention: arguments pushed left to right, callee cleans the stack,
so the return path needs `retf N` with the right N. Returns go in AX, or
DX:AX for longs and far pointers. Generate the table and the stubs from spec
files at build time rather than writing them by hand.

The reverse direction is needed almost immediately, because the message loop
calls application `WndProc`s: build a 16-bit frame, push the four arguments,
far-call, recover the return value.
