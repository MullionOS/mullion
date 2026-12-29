#ifndef WIN311_NETPUB_H
#define WIN311_NETPUB_H

#include "types.h"

/*
 * netpub.c - this computer found by others while it shares a folder,
 * milestone 46: WS-Discovery and its metadata for Windows' Network view,
 * mDNS for NAME.local and _smb._tcp, LLMNR for NAME. Nothing is sent or
 * answered while no folder is shared.
 */

/* From PeekMessage, beside smbsrv_tick: starts answering when a folder
   is shared and there is an address, stops (saying goodbye) when not. */
void netpub_tick(void);

/* Before this computer's name or workgroup changes: goodbye under the
   old one now, and a new endpoint announced under the new one at the
   next tick. */
void netpub_withdraw(void);

/* The answers built for fabricated questions, with no network in it. */
void netpub_selftest(void);

#endif
