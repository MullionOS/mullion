/*
 * lzexpand.h - LZEXPAND.DLL, written here: reading files that the era's
 * COMPRESS.EXE squeezed. See lzexpand.c.
 */
#ifndef WIN311_LZEXPAND_H
#define WIN311_LZEXPAND_H

#include "types.h"

/* The library's own error codes, which a caller tells from a handle by
   the sign. */
#define LZERROR_BADINHANDLE   (-1)
#define LZERROR_BADOUTHANDLE  (-2)
#define LZERROR_READ          (-3)
#define LZERROR_WRITE         (-4)
#define LZERROR_GLOBALLOC     (-5)
#define LZERROR_GLOBLOCK      (-6)
#define LZERROR_BADVALUE      (-7)
#define LZERROR_UNKNOWNALG    (-8)

LONG W16LZCopy(WORD src, WORD dst);
int  W16LZOpenFile(DWORD name, DWORD ofstruct, WORD style);
int  W16LZInit(WORD src);
LONG W16LZSeek(WORD h, LONG off, int origin);
int  W16LZRead(WORD h, DWORD buf, int count);
void W16LZClose(WORD h);
int  W16LZStart(void);
LONG W16CopyLZFile(WORD src, WORD dst);
void W16LZDone(void);
int  W16GetExpandedName(DWORD src, DWORD dst);

/* Decompresses a whole SZDD image held in memory, for the boot check:
   the number of bytes written, or a negative LZERROR. */
int  lz_expand_mem(const uint8_t *in, uint32_t n, uint8_t *out, uint32_t max);

int  lz_selftest(void);

#endif
