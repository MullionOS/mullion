#ifndef WIN311_MMIO_H
#define WIN311_MMIO_H

#include "types.h"

/*
 * mmio.h - MMSYSTEM's chunked file I/O, milestone 16.31.
 *
 * **IT IS NOT THE CHUNKED FILE READER THE NAME SUGGESTS**, and finding
 * that out was the 16.14 question asked of SOUNDREC.EXE, which is the
 * one application in the distribution that imports any of it. Four of
 * its eight `mmioOpen` call sites open a MEMORY file - a RIFF image
 * built inside a Win16 global block, reached through the `'MEM '` I/O
 * procedure named in a structure the caller supplies - and the other
 * four open a real file, three to read and one to create.
 *
 * So `mmioOpen` is two things behind one name, and a reader that
 * implemented only the obvious one would get three of the eight.
 *
 * **THE WHOLE FILE IS THE BUFFER**, which is what makes the two one
 * piece of code rather than two. A memory file already IS its buffer;
 * a disk file is read into one at open and written back at close. That
 * is the trade 16.29 made for MCI and the argument is the same one:
 * the alternative is a windowed buffer whose only benefit is files
 * nobody here has, the distribution's own WAVs are between five and
 * sixteen kilobytes, and the memory floor is four gigabytes. What it
 * buys is that every field of MMIOINFO means something - `pchBuffer`
 * really is the file, `pchEndRead` really is its end - so `mmioGetInfo`
 * tells the truth for both kinds.
 *
 * **AND mmioGetInfo IS WHY THE MEMORY HALF MATTERS.** It is imported by
 * SOUNDREC and by nothing else in the distribution, because a memory
 * file written past `cchBuffer` is expanded by `adwInfo[0]` bytes -
 * which reallocates the caller's block and may move it. Its one call
 * site asks, closes the file, and keeps the selector half of the
 * `pchBuffer` that came back.
 */

/* ------------------------------------------------------------------ */
/* The two structures.                                                */
/*                                                                    */
/* Measured against Open Watcom's own mmsystem.h under the Makefile's  */
/* Win16 flags, with assertions on both sizes, on thirteen MMIOINFO    */
/* offsets, on four MMCKINFO offsets and on eleven constants - and run */
/* in the wrong direction, because MMIOERR_CHUNKNOTFOUND was written   */
/* down as 261 and the compiler said 265. Seventh structure in this    */
/* project to go through that, after the DCB in 16.26 and MMSYSTEM's   */
/* four in 16.28.                                                     */
/* ------------------------------------------------------------------ */

#pragma pack(push, 1)

struct mmioinfo16 {
    DWORD dwFlags;          /*  0 */
    DWORD fccIOProc;        /*  4 */
    DWORD pIOProc;          /*  8 - far, and never called here */
    WORD  wErrorRet;        /* 12 */
    WORD  htask;            /* 14 */
    LONG  cchBuffer;        /* 16 */
    DWORD pchBuffer;        /* 20 - far */
    DWORD pchNext;          /* 24 - far */
    DWORD pchEndRead;       /* 28 - far */
    DWORD pchEndWrite;      /* 32 - far */
    LONG  lBufOffset;       /* 36 */
    LONG  lDiskOffset;      /* 40 */
    DWORD adwInfo[3];       /* 44 */
    DWORD dwReserved1;      /* 56 */
    DWORD dwReserved2;      /* 60 */
    WORD  hmmio;            /* 64 */
};

struct mmckinfo16 {
    DWORD ckid;             /*  0 */
    DWORD cksize;           /*  4 */
    DWORD fccType;          /*  8 */
    DWORD dwDataOffset;     /* 12 */
    DWORD dwFlags;          /* 16 */
};

#pragma pack(pop)

typedef char mmioinfo16_is_66[(sizeof(struct mmioinfo16) == 66) ? 1 : -1];
typedef char mmckinfo16_is_20[(sizeof(struct mmckinfo16) == 20) ? 1 : -1];

/* ------------------------------------------------------------------ */
/* The constants, out of the same header                              */
/* ------------------------------------------------------------------ */

#define MMIO_READ           0x00000000L
#define MMIO_WRITE          0x00000001L
#define MMIO_READWRITE      0x00000002L
#define MMIO_EXCLUSIVE      0x00000010L
#define MMIO_DENYWRITE      0x00000020L
#define MMIO_DENYREAD       0x00000030L
#define MMIO_DENYNONE       0x00000040L
#define MMIO_SHAREMODE      0x00000070L
#define MMIO_PARSE          0x00000100L
#define MMIO_DELETE         0x00000200L
#define MMIO_CREATE         0x00001000L
#define MMIO_EXIST          0x00004000L
#define MMIO_ALLOCBUF       0x00010000L
#define MMIO_GETTEMP        0x00020000L
#define MMIO_DIRTY          0x10000000L

#define MMIO_FINDCHUNK      0x0010
#define MMIO_FINDRIFF       0x0020
#define MMIO_FINDLIST       0x0040
#define MMIO_CREATERIFF     0x0020
#define MMIO_CREATELIST     0x0040
#define MMIO_EMPTYBUF       0x0010

#define MMIO_SEEK_SET       0
#define MMIO_SEEK_CUR       1
#define MMIO_SEEK_END       2

#define MMIOERR_BASE            256
#define MMIOERR_FILENOTFOUND    (MMIOERR_BASE + 1)
#define MMIOERR_OUTOFMEMORY     (MMIOERR_BASE + 2)
#define MMIOERR_CANNOTOPEN      (MMIOERR_BASE + 3)
#define MMIOERR_CANNOTCLOSE     (MMIOERR_BASE + 4)
#define MMIOERR_CANNOTREAD      (MMIOERR_BASE + 5)
#define MMIOERR_CANNOTWRITE     (MMIOERR_BASE + 6)
#define MMIOERR_CANNOTSEEK      (MMIOERR_BASE + 7)
#define MMIOERR_CANNOTEXPAND    (MMIOERR_BASE + 8)
#define MMIOERR_CHUNKNOTFOUND   (MMIOERR_BASE + 9)
#define MMIOERR_UNBUFFERED      (MMIOERR_BASE + 10)

#define MMIO_FOURCC(a, b, c, d) \
    ((DWORD)(uint8_t)(a) | ((DWORD)(uint8_t)(b) << 8) | \
     ((DWORD)(uint8_t)(c) << 16) | ((DWORD)(uint8_t)(d) << 24))

#define FOURCC_RIFF  MMIO_FOURCC('R', 'I', 'F', 'F')
#define FOURCC_LIST  MMIO_FOURCC('L', 'I', 'S', 'T')
#define FOURCC_MEM   MMIO_FOURCC('M', 'E', 'M', ' ')

/*
 * The cap, and it is MCI's for the same reason: a file this device will
 * not read is refused by name rather than truncated, because a
 * truncation is a recording that plays and stops.
 */
#define MMIO_MAX_FILE  (16u * 1024u * 1024u)

/* ------------------------------------------------------------------ */
/* The entry points                                                   */
/* ------------------------------------------------------------------ */

WORD  W16mmioOpen(DWORD name, DWORD info, DWORD flags);
WORD  W16mmioClose(WORD h, WORD flags);
LONG  W16mmioRead(WORD h, DWORD buf, LONG n);
LONG  W16mmioWrite(WORD h, DWORD buf, LONG n);
LONG  W16mmioSeek(WORD h, LONG off, int origin);
WORD  W16mmioGetInfo(WORD h, DWORD info, WORD flags);
WORD  W16mmioSetInfo(WORD h, DWORD info, WORD flags);
WORD  W16mmioAdvance(WORD h, DWORD info, WORD flags);
WORD  W16mmioFlush(WORD h, WORD flags);
WORD  W16mmioDescend(WORD h, DWORD ck, DWORD parent, WORD flags);
WORD  W16mmioAscend(WORD h, DWORD ck, WORD flags);
WORD  W16mmioCreateChunk(WORD h, DWORD ck, WORD flags);
DWORD W16mmioStringToFOURCC(DWORD s, WORD flags);
WORD  W16mmioSetBuffer(WORD h, DWORD buf, LONG len, WORD flags);
DWORD W16mmioInstallIOProc(DWORD fcc, DWORD proc, DWORD flags);
LONG  W16mmioSendMessage(WORD h, WORD msg, LONG p1, LONG p2);
WORD  W16mmioRename(DWORD from, DWORD to, DWORD info, DWORD flags);

/* Everything a finished task still had open. Written beside the table
   rather than after the bug, which is the third time - see the note in
   mmio.c. */
void mmio_task_ended(int task);

/* The check, which is arithmetic on a file this file builds itself. */
void mmio_selftest(void);

#endif /* WIN311_MMIO_H */
