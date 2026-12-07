# Kickoff prompt

Unzip this, `cd` into it, and paste the block below as your first message.
Everything after it lives in CLAUDE.md, which gets read automatically, so
later sessions only need a one-line "continue with milestone N".

---

```
This repo is a clean-room reimplementation of the Windows 3.11 runtime as a
bootable 32-bit x86 kernel. The aim is to load and execute unmodified Win16
NE binaries natively. Read CLAUDE.md first: it has the settled architecture
decisions, the milestone list, the conventions, and the gotchas already paid
for. docs/notes/ has working references for the NE format and for selector
setup.

Verify the environment before writing anything: run `make` and confirm
kernel.elf links warning-free, then `make test-ne` and confirm the dumper
reports 3 records and 5 patch sites on the synthetic module. If either
fails, fix that before starting new work.

Then start milestone 2: PS/2 keyboard and mouse with a real event queue.
Specifically:

- src/kernel/ps2.c: controller init, IRQ1 keyboard and IRQ12 mouse, set 1
  scancode translation, three-byte mouse packets with overflow and sign
  handling. Set up an IDT and PIC remapping to 0x20/0x28 as part of this.
- src/kernel/event.c: a single unified event queue that both devices feed,
  with the shape Win16 expects later: message, wParam, lParam, time, point.
- A mouse cursor drawn by XOR so it can be removed and redrawn without a
  full repaint, since there is no GDI or damage tracking yet.
- Move the window chrome painting out of main.c into src/kernel/wm.c while
  you are there. main.c should end up as boot, tag walk, subsystem init,
  message loop.

Work in small steps and keep `make` warning-free at each one. Log through
kprintf with a short subsystem prefix. Before adding a source file, add it
to the Makefile's OBJS. Ask me before changing anything listed under
"Architecture decisions" in CLAUDE.md.

I can't easily eyeball QEMU output for every change, so make `make
run-headless` prove things over serial: log the framebuffer geometry, every
keypress with its translated code, and mouse deltas, so a boot log alone
tells us whether input works.
```

---

## Notes on why the prompt is shaped like this

- It points at CLAUDE.md rather than repeating it, so it stays valid as the
  project grows.
- It asks for verification of the existing build first. A session that
  starts by breaking something that already worked is hard to unpick.
- It names the files to create. Left unspecified, the structure drifts.
- It asks for serial output as the acceptance criterion, because a graphical
  result you cannot see is not evidence.
- It fences the architecture decisions. Those were expensive to settle and
  should not be quietly revised mid-task.

## Follow-up prompts

Once milestone 2 lands, the pattern for each subsequent one is short:

```
Milestone 3 from CLAUDE.md: bitmap font and TextOut. Recreate an 8x13
system font as a C array (no extracted Microsoft font data), add
src/kernel/font.c with glyph blitting, and put caption text in the window
chrome. Keep make warning-free and log the glyph count at init.
```
