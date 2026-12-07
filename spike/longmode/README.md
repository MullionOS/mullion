# Spike: can a 64-bit kernel run our 16-bit code?

One question, asked because the answer decides whether this project can be
64-bit at all:

> Can a long-mode kernel execute 16-bit protected-mode code out of an LDT,
> at ring 3, and be re-entered by a software interrupt from it?

That is exactly what `src/kernel/win16.c` does today in 32-bit protected
mode. Architecture decision 1 originally asserted that long mode could not,
which is why the kernel is 32-bit. This settles it.

## Answer

**Yes.** Under QEMU:

```
spike: long mode reached, 64-bit code running
spike: tss and ldt loaded, dropping to 16-bit ring 3
spike: returned from 16-bit code
spike:   checkpoint ax 0x2345
spike:   final ax      0x3456
spike: VERDICT - OK, option B works on this processor
```

`0x2345` is computed in registers, which proves 16-bit execution. `0x3456`
adds a word read through `DS`, which proves the segment base is applied -
in 64-bit mode it would be ignored, so this is the check that says we are
genuinely in compatibility mode rather than getting away with something.

## Running it

```
make test        # boot under a legacy BIOS, print the verdict
make test-uefi   # the same through UEFI firmware, via OVMF
make run         # interactive, serial on stdio
```

Both are worth running. They exercise different halves of GRUB and, as it
turned out, get handed different framebuffers.

## On real hardware

There are two artifacts, and **the EFI binary is the one to try first**.

### The easy way: one file, no imaging tool

`make efi` produces **`BOOTX64.EFI`**. Format a USB stick as FAT32 in
Windows, make the path `EFI\BOOT\` on it, and copy the file in as
`BOOTX64.EFI`. That is the whole procedure - no Rufus, no Etcher, no DD
mode, no partition type to get right.

It works because `grub-mkstandalone` packs the config, every module GRUB
needs and the kernel itself into one executable with an internal memdisk.
Nothing is looked up on a filesystem afterwards.

That is not a convenience, it is the fix for a real failure: a
`grub-mkrescue` ISO written to a USB stick boots the FAT image embedded
in it and then has to go and find its modules and config back on the
ISO9660 filesystem. On some firmware that fails, and GRUB drops to a
rescue prompt it has no video to draw - which from the outside is a black
screen and nothing else.

`make usb` wraps the same binary in `spike-usb.img`, a 64MB FAT32 ESP,
for anyone who would rather write an image than copy a file.

### The ISO

`make iso` still builds `spike.iso`, hybrid BIOS and UEFI, which is what
to use for optical media or a virtual machine. Written to a USB stick it
is subject to the problem above.

### Firmware settings

- **Secure Boot has to be off.** This GRUB is not signed by anyone
  Microsoft trusts, and will be refused without much explanation.
- Legacy/CSM may be on or off. Both boot paths work.

### Reading the answer

The verdict is painted on the screen, because a machine built this decade
almost certainly has no COM header. It reports in stages, so that a
failure says *where* it stopped rather than only *that* it stopped:

| What you see | What it means |
|---|---|
| Nothing at all | GRUB did not start, or has no video. Not an answer. |
| **GRUB menu** | GRUB works. It waits ten seconds, so this is visible. |
| **Blue, "1 VIDEO"** | The kernel reached long mode and can paint. |
| **Yellow, "2 ENTERING 16 BIT"** | Every descriptor table is loaded; the next instruction is the IRETQ. Stopping here means the processor went somewhere undefined without raising a fault - the one outcome no handler can catch. |
| **Green, "PASS"** | A 64-bit kernel ran our 16-bit code. Option B is real. |
| **Red, "FAIL"** | It did not. `VEC`, `ERR` and `CS` are underneath, and those three numbers are what to report. |

### A virtual machine is not a bad test

QEMU without KVM *emulates* the processor, so "it passes in QEMU" says
nothing about errata. A hypervisor using **VT-x or AMD-V is different**:
guest instructions execute on the real decoder, so 16-bit protected mode
inside a long-mode guest genuinely exercises the silicon. Booting
`spike.iso` in VirtualBox, or in a Hyper-V generation 2 machine with
Secure Boot disabled, is therefore a much stronger result than QEMU and
much easier to arrange than a USB stick.

It is not quite bare metal - a hypervisor is entitled to intercept and
emulate - but it is the same processor doing the decoding, and a green
screen there is real evidence.

## What it does, in order

1. `boot.S` takes Multiboot2's 32-bit protected mode handover, builds a
   1GB identity map of 2MB pages, turns on PAE, sets `EFER.LME`, turns on
   paging, and far jumps to a 64-bit code segment.
2. `main.c` builds a TSS - needed only so an interrupt from ring 3 has a
   stack - and an LDT holding a 16-bit code and a 16-bit data descriptor,
   both DPL 3. It installs an IDT with DPL 3 gates on `0x30` and `0x31`,
   and exception handlers on 0 to 19 so that a failure reports itself.
3. `low.S` pushes an IRETQ frame naming the 16-bit selectors and takes it.
4. The 16-bit payload establishes `DS` from `CS`, computes a value, traps
   through `INT 0x30`, reads a word through `DS`, and traps through
   `INT 0x31`, which unwinds to the 64-bit caller.

## Gotchas paid for here

Four of these were paid for getting the thing to boot and be readable at
all, rather than by the experiment itself. That is the usual ratio.

- **`grub-mkrescue` makes a BIOS-only ISO unless the EFI target is
  installed.** With only `grub-pc-bin` present it emits one El Torito
  image, platform BIOS, and a UEFI machine then has nothing to boot - it
  does not fail, it does not appear. `grub-efi-amd64-bin` and `mtools`
  are what add the second image. Check with
  `xorriso -indev x.iso -report_el_torito plain`.
- **GRUB needs `insmod all_video` to satisfy a framebuffer request under
  UEFI.** Without it the log says "no suitable video mode found" and the
  kernel gets no framebuffer tag at all. Under BIOS it works anyway,
  which is exactly how the problem hides.
- **A framebuffer is not necessarily 32 bits a pixel.** OVMF handed over
  800x600 at 24. The tag carries the red, green and blue field positions
  and sizes; compose pixels from those rather than assuming a layout.
- **One gigabyte of identity map is not enough.** The framebuffer sits
  high in the physical address space - QEMU puts it at `0xFD000000` - so
  a map that stops at 1GB covers the code and nothing it wants to draw
  on. Worse, the fault handler then faulted while painting the failure
  screen, and reported forever: a fault reporter needs a recursion guard.
- **A missing glyph must be visibly missing.** Falling back to the space
  glyph silently ate five letters and the screen read "16 BI RA I L DE",
  which looks like a rendering bug rather than a font that is too small.
  It draws a hollow box now. This rule was already written down for the
  kernel's own font and was broken here anyway.

- **The user bit has to be set at every paging level**, not only the leaf.
  The first run faulted with `cs = 0x000f` and `rip = 0` - the segment
  transition had already succeeded - and a page fault with error code 5,
  a user-mode read of a *present* page. Nothing in that error mentions
  privilege levels, and it looks exactly like a rejected segment until
  you decode it.
- **System descriptors are sixteen bytes in long mode.** The LDT and TSS
  descriptors are not the eight-byte ones from 32-bit; writing eight and
  loading it faults with a confusing error code.
- **`D/B` and `L` must both be clear** on a 16-bit code descriptor. `D/B`
  set decodes the code as 32-bit, `L` set decodes it as 64-bit, and both
  mistakes produce the same symptom: a fault on the first instruction.
- **The IDT gate for a software interrupt from ring 3 needs DPL 3**, or
  the `INT` is itself a general protection fault.
- Long mode's `IRET` always pops all five slots, so `SS` and `RSP` are not
  optional the way they are in 32-bit.

## Deliberately not shared with the kernel

Not one line of source comes from `src/`. Whatever this proves, it proves
about the processor rather than about our own scaffolding.
