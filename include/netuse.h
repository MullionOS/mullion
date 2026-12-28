#ifndef WIN311_NETUSE_H
#define WIN311_NETUSE_H

#include "types.h"
#include "gdi.h"

/*
 * netuse.c - connecting network drives, milestone 42: WfW's Connect
 * Network Drive and Disconnect Network Drive dialogs, the password box,
 * saved connections and the WNet calls a Win16 program makes. The
 * protocol is smb2.c and the drive is smbfs.c; this is what a person and
 * a program see of them.
 */

/* The dialogs; the letter connected or disconnected, or 0. */
char netuse_connect_dialog(HWND owner);
char netuse_disconnect_dialog(HWND owner);

/* WfW's Share Directory for PATH and Stop Sharing Directory, milestone
   45: 0 when a directory was shared or stopped, -1 if not. */
int  netuse_share_dialog(HWND owner, const char *path);
int  netuse_stop_share_dialog(HWND owner);

/*
 * Connect LETTER to UNC, with the saved password if there is one and
 * asking for one if not - OWNER the window to ask over, 0 for nobody, in
 * which case only a saved one is tried. REMEMBER keeps it to be made again
 * at startup. 0, or -1 with the reason said (when there is an owner).
 */
int  netuse_connect(char letter, const char *unc, HWND owner, int remember);

/*
 * The shared directories of the computer NAME at IP, logging on as the
 * account last used for it, or asking OWNER's person who to log on as:
 * how many, -1 with the server's reason in *STATUS, or -2 when the person
 * cancelled the box. The account is kept for netuse_connect, so opening a
 * share listed this way does not ask again. Milestone 46.
 */
struct srvsvc_share;
int  netuse_list_shares(HWND owner, const char *name, uint32_t ip,
                        struct srvsvc_share *out, int max, uint32_t *status);

/* Disconnect LETTER, forgetting it at startup too: 0, -2 while a file on
   it is open, -1 when it is not a network drive. */
int  netuse_disconnect(char letter);

/* From Program Manager's timer: the connections kept from the last
   session, made again once the network has an address. 1 if it put up
   a box. */
int  netuse_poll(HWND owner);

#endif
