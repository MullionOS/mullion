#ifndef WIN311_SMBFS_H
#define WIN311_SMBFS_H

#include "types.h"

/*
 * A network share as a drive letter, milestone 42: smb2.c's client
 * behind the VFS, so File Manager, the MS-DOS Prompt and every Win16
 * program see `\\SERVER\SHARE` as N: or whichever letter it was given.
 */

#define SMB_MAX_SHARES  8

/*
 * Connect LETTER to the share UNC, `\\server\share`, as USER - which may
 * be `DOMAIN\user` - with PASSWORD. Zero, or negative with the server's
 * NTSTATUS or one of ours in *STATUS; smb_status_text says it as a
 * sentence. The password itself is not kept: its NT hash is, in memory
 * while the drive is connected, so a dropped connection can be made again.
 */
int  smb_use(char letter, const char *unc, const char *user,
             const char *password, uint32_t *status);
int  smb_unuse(char letter);        /* -2 while a file on it is open */

/* The same with the password's NT hash, which is what a saved connection
   keeps - ntlm_hash makes one. */
int  smb_use_hash(char letter, const char *unc, const char *user,
                  const uint8_t hash[16], uint32_t *status);

/* What LETTER is connected to, `\\server\share`; 0 if it is not one. */
int  smb_connection(char letter, char *unc, int max);

/* A status as a sentence for a message box, in this project's words. */
const char *smb_status_text(uint32_t status);

/* The VFS driver. */
extern const struct vfs_ops g_smb_ops;

void smb_selftest(void);

#endif
