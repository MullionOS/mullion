/*
 * ver.h - VER.DLL, written here. See ver.c.
 */
#ifndef WIN311_VER_H
#define WIN311_VER_H

#include "types.h"

DWORD W16GetFileVersionInfoSize(DWORD name, DWORD handle);
BOOL  W16GetFileVersionInfo(DWORD name, DWORD handle, DWORD len, DWORD data);
BOOL  W16VerQueryValue(DWORD block, DWORD subblock, DWORD buffer, DWORD cb);
WORD  W16VerFindFile(WORD flags, DWORD file, DWORD windir, DWORD appdir,
                     DWORD curdir, DWORD curlen, DWORD destdir, DWORD destlen);

WORD  W16VerLanguageName(WORD lang, DWORD buf, WORD max);
DWORD W16VerInstallFile(WORD flags, DWORD srcname, DWORD destname,
                        DWORD srcdir, DWORD destdir, DWORD curdir,
                        DWORD tmpfile, DWORD tmplen);

int   ver_selftest(void);

#endif
