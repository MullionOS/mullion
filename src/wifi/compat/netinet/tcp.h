/* The TCP header, which em(4) needs for one offset: where the checksum
   is, so the card knows where to put the one it computes. RFC 9293's
   layout. MIT licence, as the tree. */
#ifndef WIFI_NETINET_TCP_H
#define WIFI_NETINET_TCP_H
#include "bsd.h"
struct tcphdr {
    uint16_t th_sport, th_dport;
    uint32_t th_seq, th_ack;
    uint8_t  th_x2:4, th_off:4;
    uint8_t  th_flags;
    uint16_t th_win;
    uint16_t th_sum;
    uint16_t th_urp;
} __packed;
_Static_assert(__builtin_offsetof(struct tcphdr, th_sum) == 16, "tcphdr");
#endif
