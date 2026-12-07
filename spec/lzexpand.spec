# lzexpand.spec - LZEXPAND.DLL, written here for Office 4.2's SETUP.EXE.
#
# All ten of the library's entry points, though SETUP wants three:
# they are one decompressor behind ten doors, and the other seven are a
# few lines each over it. See lzexpand.c.
#
# A handle is a WORD here and a negative answer is an LZERROR, which a
# caller tells from a handle by the sign - so the returns are `int` and
# `long`, sign-extended into AX and DX:AX as the API declares them.

1   LZCOPY           ww    long  W16LZCopy
2   LZOPENFILE       ppw   int   W16LZOpenFile
3   LZINIT           w     int   W16LZInit
4   LZSEEK           wli   long  W16LZSeek
5   LZREAD           wpi   int   W16LZRead
6   LZCLOSE          w     void  W16LZClose
7   LZSTART          -     int   W16LZStart
8   COPYLZFILE       ww    long  W16CopyLZFile
9   LZDONE           -     void  W16LZDone
10  GETEXPANDEDNAME  pp    int   W16GetExpandedName
