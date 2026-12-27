#ifndef WIN311_NETBROWSE_H
#define WIN311_NETBROWSE_H

#include "types.h"

/*
 * Finding the computers that share folders, and their addresses,
 * milestone 42 - see netbrowse.c. WfW browsed its workgroup over NetBIOS;
 * a network now announces a Windows machine through WS-Discovery and a
 * Linux or Macintosh one through multicast DNS, and answers a bare name
 * through LLMNR.
 */
struct net_computer {
    char     name[64];          /* as it calls itself: "DESKTOP-ABC" */
    uint32_t ip;
};

/* The computers that answer within WAIT_MS, at most MAX: how many. Kept
   too, so that a name found here is resolved without asking again. */
int netbrowse(struct net_computer *out, int max, uint32_t wait_ms);

/* A name as an address: dotted, ".local" by mDNS, then DNS, then what a
   browse found, then LLMNR. 0, or -1 when nothing answered. */
int netname_resolve(const char *name, uint32_t *ip);

/* The parts with no network in them, against fabricated answers. */
void netbrowse_selftest(void);

#endif
