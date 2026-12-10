# toolhelp.spec - TOOLHELP.DLL, milestone 16.36.
#
# **TWO ENTRY POINTS OUT OF THIRTY-EIGHT, AND THAT IS THE MEASUREMENT
# RATHER THAN A STARTING POINT.** TOOLHELP is a debugger's library -
# walking the global heap, the module list, the task list, a stack - and
# of the 245 binaries the distribution ships, exactly one imports
# anything from it: PACKAGER.EXE, which wants these two. So this is the
# pair rather than the library, and the other thirty-six are absent
# rather than stubbed.
#
# **AND THEY ARE THE OPPOSITE OF 16.31's OLE SERVER.** That milestone
# accepted a registration and delivered nothing, because the event it
# promised could not happen here. These two are the other way round: a
# Win16 task really does start and really does exit on every WinExec, so
# the notifications have real moments, and not delivering them would be
# the false answer rather than the cautious one.
#
# **THE VENDOR SPELLS THE SECOND ONE NotifyUnRegister**, with a capital
# R, where the published export name is NOTIFYUNREGISTER. The spec
# resolves by ordinal and the name beside it is what the boot check
# compares against the published table, so the uppercase form is the one
# that belongs here - see win16_check_ordinals.
#
# What PACKAGER wants them for was read out of its own callback rather
# than guessed: the procedure tests wID against 4 and 5 and nothing else,
# which is NFY_STARTTASK and NFY_EXITTASK, and it records a handle on the
# first and compares one on the second. That is how an OLE container
# notices the server it launched going away.

73  NOTIFYREGISTER   wpw  bool  W16NotifyRegister
74  NOTIFYUNREGISTER w    bool  W16NotifyUnregister

# Word 6 asks which module a task is; see win16misc.c.
65  TASKFINDHANDLE   pw   bool  W16TaskFindHandle
# Acrobat 2.0's SETUP.EXE asks whether a module is there by name.
61  MODULEFINDNAME   pp   word  W16ModuleFindName
# Acrobat Exchange 2.0 asks how much memory there is; see toolhelp.c.
72  MEMMANINFO       p    bool  W16MemManInfo
