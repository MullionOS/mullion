/*
 * registry.h - the registration database, milestone 16.23.
 *
 * **THIS IS NOT THE WINDOWS 95 REGISTRY AND IT IS NOT A SMALL VERSION
 * OF ONE.** 3.1's registry is one tree, `HKEY_CLASSES_ROOT`, holding
 * one unnamed string per key and nothing else - no hives, no value
 * names, no types beyond REG_SZ, no per-user anything. Settings lived
 * in INI files and still do here; see profile.c.
 *
 * What it is FOR was measured rather than remembered, by reading the
 * key paths out of the shipped binaries' data segments. Two things,
 * and only two:
 *
 *   file associations   .BMP           -> PBrush
 *                       PBrush\shell\open\command -> pbrush.exe %1
 *
 *   OLE registration    <class>\protocol\StdFileEditing\server
 *                       <class>\protocol\StdFileEditing\verb\0
 *                       <class>\protocol\StdExecute\server
 *
 * So it is a string-to-string map over a path namespace, four or five
 * components deep, and the whole of the API is seven calls - which are
 * SHELL.DLL's ordinals 1 to 7. The database is what that library was
 * built around; drag and drop arrived later, at 9 to 13.
 *
 * The constants below are Open Watcom's `shellapi.h`, checked against
 * it rather than typed from memory.
 */
#ifndef WIN311_REGISTRY_H
#define WIN311_REGISTRY_H

#include "types.h"

/* The one root there is. An HKEY is a DWORD. */
#define HKEY_CLASSES_ROOT       1ul

/* The one value type there is. */
#define REG_SZ                  1

#define ERROR_SUCCESS           0L
#define ERROR_BADDB             1L
#define ERROR_BADKEY            2L
#define ERROR_CANTOPEN          3L
#define ERROR_CANTREAD          4L
#define ERROR_CANTWRITE         5L
#define ERROR_OUTOFMEMORY       6L
#define ERROR_INVALID_PARAMETER 7L
#define ERROR_ACCESS_DENIED     8L

typedef DWORD HKEY;

/*
 * The store, which has no handles in it.
 *
 * That separation is 16.22's lesson applied before it was needed rather
 * than after: the handle table is a lifetime problem and the map is
 * not, and keeping them apart means the map can be reasoned about - and
 * checked - without a task, a selector or an open key anywhere near it.
 *
 * A path is components separated by backslashes, matched WITHOUT REGARD
 * TO CASE, with no leading or trailing separator. The root is "".
 */
#define REG_PATH_MAX    128     /* the longest path measured is 35 */
#define REG_VALUE_MAX   128
#define REG_KEYS_MAX    4096

void reg_init(void);

/* A key with no value is still a key - that is most of the tree. */
int  reg_create(const char *path);
int  reg_exists(const char *path);
int  reg_set(const char *path, const char *value);
int  reg_get(const char *path, char *out, int max);   /* -1: no such key */
int  reg_delete(const char *path);                    /* and its subkeys */
int  reg_enum(const char *path, int index, char *out, int max);
int  reg_count(void);

/* A 3.1 .REG file merged: keys set, or -1 if it is not one. */
int  reg_merge_text(const char *text, int len);
int  reg_merge_file(const char *path);

/* Every key a task left open, closed. See the countdown in registry.c. */
void reg_owner16(int on);
int  reg_task_ended(int task);
void reg_tick(void);        /* from PeekMessage: write once changes stop */
void reg_flush(void);       /* at shutdown: write now */

/* The API. */
LONG RegOpenKey(HKEY key, const char *sub, HKEY *out);
LONG RegCreateKey(HKEY key, const char *sub, HKEY *out);
LONG RegCloseKey(HKEY key);
LONG RegDeleteKey(HKEY key, const char *sub);
LONG RegSetValue(HKEY key, const char *sub, DWORD type,
                 const char *value, LONG cb);
LONG RegQueryValue(HKEY key, const char *sub, char *out, LONG *cb);
LONG RegEnumKey(HKEY key, DWORD index, char *out, LONG cb);

int  reg_selftest(void);

#endif
