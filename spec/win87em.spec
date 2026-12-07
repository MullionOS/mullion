# win87em.spec - the coprocessor library, milestone 16.11.
#
# ONE ENTRY POINT, and that is not a subset chosen here: the whole
# shipped 3.11 distribution imports exactly `__FPMATH` from this module
# and nothing else. Seven binaries want it - CALC, RASMON, FAXVIEW,
# FAXCOVER, HPPCL5E and two more - and none of them touches WEP,
# __WIN87EMINFO, __WIN87EMSAVE or __WIN87EMRESTORE.
#
# The last two are the interesting absence. They are how Windows saved
# and restored coprocessor state across a task switch, and nothing needs
# them here because `sched.c` already saves the whole FPU eagerly on
# every switch - a responsibility that moved out of the API and into the
# scheduler, which is decision 10 in miniature.
#
# **`regs` BECAUSE THE ARGUMENT IS IN BX**, not on the stack. This is
# not a PASCAL entry point: it is called through a far pointer with a
# function code in BX and a 32-bit argument in DX:AX, and it answers in
# DX:AX with CF as a status. Nothing on the stack means the generated
# `retf` cleans nothing, which is right rather than merely harmless.
1   __FPMATH        -     regs   Win16FPMath
