# win32s16.spec - WIN32S16, Win32s's own 16-bit library, as far as the
# 16-bit half of a universal thunk asks for it: turning a 16:16 pointer
# into the 32-bit program's address and back. Ordinals out of the
# library's own export table. Handlers in w32ut.c.

45  UTSELECTOROFFSETTOLINEAR  p   dword  W16UTSelectorOffsetToLinear
46  UTLINEARTOSELECTOROFFSET  d   dword  W16UTLinearToSelectorOffset
