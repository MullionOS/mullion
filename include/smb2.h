#ifndef WIN311_SMB2_H
#define WIN311_SMB2_H

#include "types.h"
#include "ntlm.h"

/*
 * An SMB 2 and 3 client: one connection to one server, one session and
 * one share on it. Milestone 42; see smb2.c. Paths are UTF-16LE, relative
 * to the share, with backslashes and no leading one; smbfs.c turns what a
 * program spells into them.
 */

/* The NTSTATUS values anything here tells apart. */
#define NT_SUCCESS               0x00000000u
#define NT_PENDING               0x00000103u
#define NT_BUFFER_OVERFLOW       0x80000005u
#define NT_NO_MORE_FILES         0x80000006u
#define NT_INVALID_PARAMETER     0xC000000Du
#define NT_END_OF_FILE           0xC0000011u
#define NT_MORE_PROCESSING       0xC0000016u
#define NT_ACCESS_DENIED         0xC0000022u
#define NT_NAME_NOT_FOUND        0xC0000034u
#define NT_NAME_COLLISION        0xC0000035u
#define NT_PATH_NOT_FOUND        0xC000003Au
#define NT_SHARING_VIOLATION     0xC0000043u
#define NT_LOGON_FAILURE         0xC000006Du
#define NT_ACCOUNT_RESTRICTION   0xC000006Eu
#define NT_PASSWORD_EXPIRED      0xC0000071u
#define NT_ACCOUNT_DISABLED      0xC0000072u
#define NT_DISK_FULL             0xC000007Fu
#define NT_FILE_IS_A_DIRECTORY   0xC00000BAu
#define NT_NOT_SUPPORTED         0xC00000BBu
#define NT_NETWORK_NAME_DELETED  0xC00000C9u
#define NT_BAD_NETWORK_NAME      0xC00000CCu
#define NT_DIRECTORY_NOT_EMPTY   0xC0000101u
#define NT_NOT_A_DIRECTORY       0xC0000103u
#define NT_USER_SESSION_DELETED  0xC0000203u
#define NT_NETWORK_SESSION_EXPIRED 0xC000035Cu

/* Our own, for what never reached a server: no answer, or a reply that
   made no sense. Customer-coded, as NTSTATUS allows. */
#define NT_MULLION_NO_SERVER     0xE0000001u
#define NT_MULLION_BAD_REPLY     0xE0000002u
#define NT_MULLION_ENCRYPTED     0xE0000003u

/* Desired access, share access, disposition and options for create. */
#define SMB_READ_DATA        0x00000001u
#define SMB_WRITE_DATA       0x00000002u
#define SMB_APPEND_DATA      0x00000004u
#define SMB_READ_ATTRIBUTES  0x00000080u
#define SMB_WRITE_ATTRIBUTES 0x00000100u
#define SMB_DELETE           0x00010000u
#define SMB_READ_CONTROL     0x00020000u
#define SMB_SYNCHRONIZE      0x00100000u

#define SMB_SHARE_ALL        0x00000007u

#define SMB_OPEN             1
#define SMB_CREATE           2
#define SMB_OPEN_IF          3
#define SMB_OVERWRITE_IF     5

#define SMB_DIRECTORY_FILE   0x00000001u
#define SMB_NON_DIRECTORY    0x00000040u
#define SMB_DELETE_ON_CLOSE  0x00001000u

/* File attributes, as Windows keeps them; the low six are DOS's own. */
#define SMB_ATTR_DIRECTORY   0x00000010u
#define SMB_ATTR_NORMAL      0x00000080u

/* What a create says about the file it opened. Times are FILETIME. */
struct smb2_info {
    uint32_t attr;
    uint64_t size;
    uint64_t write_time;
};

struct smb2_conn;

/*
 * Connect to IP:PORT, authenticate with AUTH and attach the share
 * `\\SERVER\SHARE`. NULL on failure, with the reason in *STATUS - an
 * NTSTATUS or one of ours. The connection keeps nothing of the password.
 */
struct smb2_conn *smb2_connect(uint32_t ip, uint16_t port,
                               const char *server, const char *share,
                               struct ntlm *auth, uint32_t *status);
void     smb2_disconnect(struct smb2_conn *c);

/* The last status the server answered, and whether the connection is
   gone - a reset, a timeout, or a session the server ended. */
uint32_t smb2_status(struct smb2_conn *c);
int      smb2_dead(struct smb2_conn *c);
uint16_t smb2_dialect(struct smb2_conn *c);
int      smb2_signing(struct smb2_conn *c);
int      smb2_encrypted(struct smb2_conn *c);
int      smb2_can_write(struct smb2_conn *c);

/* The operations; zero, a count, or negative with the status kept. */
int smb2_create(struct smb2_conn *c, const uint8_t *path, uint32_t plen,
                uint32_t access, uint32_t attr, uint32_t disposition,
                uint32_t options, uint8_t fid[16], struct smb2_info *info);
int smb2_close(struct smb2_conn *c, const uint8_t fid[16]);
int smb2_read(struct smb2_conn *c, const uint8_t fid[16], uint64_t off,
              void *buf, uint32_t len);
int smb2_write(struct smb2_conn *c, const uint8_t fid[16], uint64_t off,
               const void *buf, uint32_t len);

/* Directory entries in FileBothDirectoryInformation form, as many as fit
   in MAX; 0 when there are no more. RESTART starts from the beginning. */
int smb2_query_dir(struct smb2_conn *c, const uint8_t fid[16], int restart,
                   void *buf, uint32_t max);

/* Set a file's information of class CLASS; query a volume's, of class
   CLASS, into BUF. */
int smb2_set_info(struct smb2_conn *c, const uint8_t fid[16], int cls,
                  const void *data, uint32_t len);
int smb2_query_fs(struct smb2_conn *c, const uint8_t fid[16], int cls,
                  void *buf, uint32_t max);

/* The largest single read or write, which this keeps at 64K so that
   every request costs one credit. */
uint32_t smb2_max_io(struct smb2_conn *c);

#endif
