/* IPv4 addresses, which net80211 only needs the shape of. MIT licence,
   as the tree. */
#ifndef WIFI_NETINET_IN_H
#define WIFI_NETINET_IN_H
#include "bsd.h"
struct in_addr { uint32_t s_addr; };
#define IPPROTO_IP 0
#define IPPROTO_TCP 6
#define IPPROTO_UDP 17
#endif
