#ifndef WIN311_SRVSVC_H
#define WIN311_SRVSVC_H

#include "types.h"
#include "ntlm.h"

/*
 * What a server shares, milestone 42: NetrShareEnum over DCE/RPC on its
 * IPC$ pipe - see srvsvc.c. The disk shares only, without the hidden ones.
 */
struct srvsvc_share {
    char name[64];
    char remark[64];
};

/* The shares of SERVER at IP:PORT, logging on with AUTH: how many, or
   -1 with the reason in *STATUS. */
int srvsvc_shares(uint32_t ip, uint16_t port, const char *server,
                  struct ntlm *auth, struct srvsvc_share *out, int max,
                  uint32_t *status);

#endif
