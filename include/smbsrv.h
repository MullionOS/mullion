#ifndef WIN311_SMBSRV_H
#define WIN311_SMBSRV_H

/*
 * smbsrv.h - folders this machine shares, milestone 45.
 *
 * An SMB 2 and 3 server on TCP 445, from Microsoft's published MS-SMB2
 * and MS-NLMP, answering from the message loop rather than a thread of
 * its own, because the VFS is the cooperative side's alone: smbsrv_tick
 * accepts, reads a whole message, answers it and sends, never waiting.
 *
 * Shares are WfW's: a name, a folder, a comment, and two passwords, one
 * for read-only access and one for full. A logon is checked against
 * them - a share-level password, as WfW had it, over a protocol that
 * asks for a user name too, which is taken and not checked.
 */

#include "types.h"

#define SMBSRV_SHARES   16
#define SMBSRV_RO       1           /* access granted */
#define SMBSRV_FULL     2

/* A share, or 0; -1 when the table is full or the name taken. A password
   is kept as its NT hash; NULL for none of that kind. */
int  smbsrv_share_add(const char *name, const char *path, const char *remark,
                      const uint8_t *ro_hash, const uint8_t *full_hash);
int  smbsrv_share_remove(const char *name);
int  smbsrv_share_count(void);

/* The Nth share in the table, or -1 past the last: its name and folder. */
int  smbsrv_share_get(int n, char *name, int nmax, char *path, int pmax);

/* The name a folder is shared as, or NULL - File Manager's status line. */
const char *smbsrv_shared_as(const char *path);

/* WfW's [network] ComputerName in SYSTEM.INI - or, never named, MULLION
   and four hex digits of the network card's address, written there. */
const char *smbsrv_computer_name(void);

/* And [network] Workgroup, or WORKGROUP. */
const char *smbsrv_workgroup(void);

/* And [network] Comment, or nothing. */
const char *smbsrv_comment(void);

/* NETCFG (spec/netcfg.spec), Control Panel's Network applet: 0 the name,
   1 the workgroup, 2 the comment, 3 the default logon name; and saving
   them, 0 done, 1 not a name, 2 not a workgroup. */
WORD W16NetCfgGet(DWORD buf, WORD which, WORD max);
WORD W16NetCfgSet(DWORD name, DWORD group, DWORD comment, DWORD user);

/* Listening on 445 while there is a share; called from PeekMessage. */
void smbsrv_tick(void);

/* A self-test boot told a share through fw_cfg opt/mullion/smbshare,
   "NAME C:\PATH PASSWORD": the share made, for a host to connect to. */
void smbsrv_boot(void);

#endif
