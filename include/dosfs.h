#ifndef DOSFS_H
#define DOSFS_H

#include "types.h"

/*
 * The Win16 file API. Declared separately from the spec-generated
 * dispatch table because main.c has to initialise it, and because the
 * layering is worth being able to see: this is a consumer of the VFS.
 */
void dosfs_init(void);

/*
 * The DOS current directory, which is one thing and lives here because
 * this is where DOS kept it. DlgDirList is the first caller; INT 21h's
 * chdir and getcwd are the next when they arrive. It always ends in a
 * backslash.
 */
const char *dos_curdir(void);
void        dos_set_curdir(const char *path);

/* INT 21h's SelectDrive and ChDir, which keep a directory PER DRIVE as
   DOS did: selecting a drive goes back to where it was left, and a ChDir
   onto another drive does not change the current drive. */
void        dos_select_drive(char letter);
void        dos_chdir(const char *full);
const char *dos_drive_curdir(char letter);
void        dos_dir_selftest(void);

/*
 * A path as the VFS needs it: a bare name joined to the current
 * directory, an absolute one left alone. It is here rather than private
 * to dosfs.c because 16.22's own note says why - "doing it in one place is
 * what stops the next caller having to remember" - and metafile.c is the
 * next caller, CreateMetaFile taking a filename the same way _lopen does.
 */
const char *dos_resolve(const char *path, char *buf, int max);

/*
 * A DOS handle over bytes that are already in memory, which is what
 * AccessResource needs and what nothing else has ever wanted: the
 * caller keeps ownership of the range and the handle is read-only.
 * See "A DOS HANDLE IS A CURSOR" in dosfs.c.
 */
int dos_handle_mem(const void *base, uint32_t size);

/*
 * Which drive an open DOS handle is on, zero-based, or -1 if the handle
 * names nothing. INT 21h's IOCTL device-information call is the caller,
 * and what it is really asking is whether the handle is a FILE rather
 * than a character device.
 */
int dos_handle_drive(WORD h);
struct vfs_file *dos_handle_file(WORD h);

/* Read, write and seek a handle with a kernel buffer, and OpenFile with
   a kernel path - for LZEXPAND, which never touches a far pointer. */
int     dos_read(WORD handle, void *buf, uint32_t n);
int     dos_write(WORD handle, const void *buf, uint32_t n);
int     dos_dup(WORD handle, int into);
int32_t dos_seek(WORD handle, int32_t off, int whence);
WORD    dos_openfile(const char *path, DWORD ofstruct, WORD style);

/*
 * Seeking an open DOS handle, which INT 21h AH=42h and `_llseek` are
 * two spellings of. Declared here rather than reached through the
 * generated thunk table, because dosint.c is a kernel caller rather
 * than a 16-bit one.
 */
DWORD Win16LSeek(WORD handle, DWORD offset, WORD origin);
/* DOS Commit File: the directory entry brought up to date, 0 or -1. */
int   dos_commit(WORD handle);

/*
 * And the rest of the same set, for the same reason: INT 21h's 3Ch to
 * 40h are create, open, close, read and write under their DOS
 * spelling, and this kernel has had all five since 11.6 under their
 * Windows one. **A 1993 PROGRAM READS ITS OWN DATA FILE THROUGH DOS
 * HANDLES**, which 16.25 found with WINHELP and 16.26 met again with
 * TERMINAL - so these are called from dosint.c rather than written
 * twice.
 */
WORD  Win16LOpen(DWORD name, WORD mode);

/* The same, from a path the caller has already resolved. OpenFile
   SEARCHES for a bare name where _lopen does not, so it has to hand
   over what it found rather than have it resolved a second time
   against somewhere else. */
WORD  Win16LOpenPath(const char *path, WORD mode);
WORD  Win16LCreat(DWORD name, WORD attr);
WORD  Win16LClose(WORD handle);
WORD  Win16LRead(WORD handle, DWORD buffer, WORD count);
WORD  Win16LWrite(WORD handle, DWORD buffer, WORD count);

/*
 * **OpenFile's OFSTRUCT**, which is the structure the CALLER supplies
 * and the only part of the call a program can read other than the
 * handle. 136 bytes, and `szPathName` is at offset 8 - measured against
 * Open Watcom's own win16.h with an assertion on both, because nine
 * fields of three widths is the shape a compiler lays out differently
 * from what anybody remembers.
 *
 * **szPathName GETS THE SHORT NAME**, which "Storage and filesystems"
 * names as one of the two places a long one could leak into Win16: the
 * field is fixed and a 1993 application sized its buffers for 8.3.
 */
#pragma pack(push, 1)
struct ofstruct16 {
    uint8_t cBytes;             /*   0 */
    uint8_t fFixedDisk;         /*   1 */
    WORD    nErrCode;           /*   2 */
    uint8_t reserved[4];        /*   4 */
    char    szPathName[128];    /*   8 */
};
#pragma pack(pop)

typedef char ofstruct16_is_136[(sizeof(struct ofstruct16) == 136) ? 1 : -1];

#endif
