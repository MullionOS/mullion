/* The IPv4 header, which net80211 reads for the DSCP field to choose an
   access category. The codepoints are RFC 2474's, 3246's, 5865's and
   2597's. MIT licence, as the tree. */
#ifndef WIFI_NETINET_IP_H
#define WIFI_NETINET_IP_H
#include "bsd.h"
#include <netinet/in.h>
struct ip {
    uint8_t  ip_hl:4, ip_v:4;
    uint8_t  ip_tos;
    uint16_t ip_len, ip_id, ip_off;
    uint8_t  ip_ttl, ip_p;
    uint16_t ip_sum;
    struct in_addr ip_src, ip_dst;
} __packed;
#define IPTOS_DSCP_CS0  0x00
#define IPTOS_DSCP_CS1  0x20
#define IPTOS_DSCP_AF11 0x28
#define IPTOS_DSCP_AF12 0x30
#define IPTOS_DSCP_AF13 0x38
#define IPTOS_DSCP_CS2  0x40
#define IPTOS_DSCP_AF21 0x48
#define IPTOS_DSCP_AF22 0x50
#define IPTOS_DSCP_AF23 0x58
#define IPTOS_DSCP_CS3  0x60
#define IPTOS_DSCP_AF31 0x68
#define IPTOS_DSCP_AF32 0x70
#define IPTOS_DSCP_AF33 0x78
#define IPTOS_DSCP_CS4  0x80
#define IPTOS_DSCP_AF41 0x88
#define IPTOS_DSCP_AF42 0x90
#define IPTOS_DSCP_AF43 0x98
#define IPTOS_DSCP_CS5  0xa0
#define IPTOS_DSCP_VA   0xb0
#define IPTOS_DSCP_EF   0xb8
#define IPTOS_DSCP_CS6  0xc0
#define IPTOS_DSCP_CS7  0xe0
#endif
