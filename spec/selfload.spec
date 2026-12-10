# selfload.spec - SELFLOAD, the kernel's stand-ins for the callbacks a
# SELF-LOADING module's own loader makes. Nothing imports these by name:
# ne_selfload writes their addresses into the empty far pointer slots of
# the table at the start of the module's first segment, one per slot, so
# each says which slot it was called through. The ordinals are ours.
#
# `regs`, because what each callback takes and returns was not known when
# they were written and is read off the caller's own stack - see
# selfload.c.

1   SLOT0C   -   regs   Win16SelfLoad0C
2   SLOT10   -   regs   Win16SelfLoad10
3   SLOT14   -   regs   Win16SelfLoad14
4   SLOT1C   -   regs   Win16SelfLoad1C
5   SLOT20   -   regs   Win16SelfLoad20
6   SLOT24   -   regs   Win16SelfLoad24
