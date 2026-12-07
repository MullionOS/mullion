#ifndef WIN311_PROFILE_H
#define WIN311_PROFILE_H

#include "types.h"

/*
 * The INI file API, which is how a Win16 program remembered anything.
 * See profile.c; the default a caller passes is the point, because a
 * system with no INI files behaves like a fresh installation rather
 * than a broken one.
 */
int  profile_get(const char *path, const char *section, const char *key,
                 const char *fallback, char *out, int max);
int  profile_get_int(const char *path, const char *section, const char *key,
                     int fallback);
BOOL profile_write(const char *path, const char *section, const char *key,
                   const char *value);

/* The cache: written back a second after the last write, by
   profile_tick from the message loop; at once by profile_flush; and
   before anything else names the file, through profile_vfs_touch. */
void profile_tick(void);
void profile_flush(void);
void profile_vfs_touch(const char *path, int listing);

#endif
