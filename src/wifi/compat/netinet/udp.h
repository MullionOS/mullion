/* The UDP header, for the same one offset as tcp.h. RFC 768's layout.
   MIT licence, as the tree. */
#ifndef WIFI_NETINET_UDP_H
#define WIFI_NETINET_UDP_H
#include "bsd.h"
struct udphdr {
    uint16_t uh_sport, uh_dport;
    uint16_t uh_ulen;
    uint16_t uh_sum;
} __packed;
_Static_assert(__builtin_offsetof(struct udphdr, uh_sum) == 6, "udphdr");
#endif
