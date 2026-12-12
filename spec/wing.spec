# wing.spec - WING, the 1994 fast graphics library, answered by this kernel
# rather than by the vendor's WING.DLL - see wing.c. Ordinals and names are
# WING.DLL's own, read out of its non-resident name table; the argument
# bytes of 1002 to 1005 were read off its own `retf N` (tools/retfscan.py)
# and agree with the SDK's prototypes, which give the rest. Its four
# internal exports - the thunks to WING32 (1500, 1501), RegisterWinGPal
# (2000) and ExceptionHandler (2001) - are WinG's own plumbing and nothing
# outside WinG's files calls them.

1001  WINGCREATEDC               -           word   WinGCreateDC
1002  WINGRECOMMENDDIBFORMAT     p           bool   W16WinGRecommendDIBFormat
1003  WINGCREATEBITMAP           wpp         word   W16WinGCreateBitmap
1004  WINGGETDIBPOINTER          wp          dword  W16WinGGetDIBPointer
1005  WINGGETDIBCOLORTABLE       wwwp        word   W16WinGGetDIBColorTable
1006  WINGSETDIBCOLORTABLE       wwwp        word   W16WinGSetDIBColorTable
1007  WINGCREATEHALFTONEPALETTE  -           word   W16WinGCreateHalftonePalette
1008  WINGCREATEHALFTONEBRUSH    wdw         word   W16WinGCreateHalftoneBrush
1009  WINGSTRETCHBLT             wiiiiwiiii  bool   W16WinGStretchBlt
1010  WINGBITBLT                 wiiiiwii    bool   W16WinGBitBlt
