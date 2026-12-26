/*
 * Ethernet, as net80211 sees it: the header, the addresses, and the
 * arpcom an ieee80211com begins with.
 *
 * Copyright (c) 2026 the Mullion authors. MIT licence, as the tree.
 */
#ifndef WIFI_NETINET_IF_ETHER_H
#define WIFI_NETINET_IF_ETHER_H

#include "bsd.h"
#include <net/if.h>

#define ETHER_ADDR_LEN  6
#define ETHER_TYPE_LEN  2
#define ETHER_CRC_LEN   4
#define ETHER_HDR_LEN   (ETHER_ADDR_LEN * 2 + ETHER_TYPE_LEN)
#define ETHER_MIN_LEN   64
#define ETHER_MAX_LEN   1518
#define ETHER_ALIGN     2
#define ETHERMTU        (ETHER_MAX_LEN - ETHER_HDR_LEN - ETHER_CRC_LEN)
#define ETHER_MAX_DIX_LEN 1536

#define ETHERTYPE_IP     0x0800
#define ETHERTYPE_ARP    0x0806
#define ETHERTYPE_REVARP 0x8035
#define ETHERTYPE_VLAN   0x8100
#define ETHERTYPE_IPV6   0x86DD
#define ETHERTYPE_PAE    0x888E
#define ETHERTYPE_EAPOL  ETHERTYPE_PAE
#define ETHERTYPE_QINQ   0x88A8

struct ether_addr { uint8_t ether_addr_octet[ETHER_ADDR_LEN]; };

struct ether_header {
    uint8_t  ether_dhost[ETHER_ADDR_LEN];
    uint8_t  ether_shost[ETHER_ADDR_LEN];
    uint16_t ether_type;
} __packed;

#define ETHER_IS_MULTICAST(a) (*(a) & 0x01)
#define ETHER_IS_BROADCAST(a) \
    (((a)[0] & (a)[1] & (a)[2] & (a)[3] & (a)[4] & (a)[5]) == 0xff)
#define ETHER_IS_ANYADDR(a) \
    (((a)[0] | (a)[1] | (a)[2] | (a)[3] | (a)[4] | (a)[5]) == 0x00)
#define ETHER_IS_EQ(a, b) (memcmp((a), (b), ETHER_ADDR_LEN) == 0)

struct arpcom {
    struct ifnet ac_if;
    uint8_t      ac_enaddr[ETHER_ADDR_LEN];
    int          ac_multicnt;
    int          ac_multirangecnt;
};

/* The multicast list, which is empty here: net.c joins no group, so the
   walk em(4) programs its filter from finds nothing. */
struct ether_multi {
    uint8_t enm_addrlo[ETHER_ADDR_LEN];
    uint8_t enm_addrhi[ETHER_ADDR_LEN];
};
struct ether_multistep { struct ether_multi *e_enm; };
#define ETHER_FIRST_MULTI(step, ac, enm) \
    do { (step).e_enm = NULL; (enm) = NULL; (void)(ac); } while (0)
#define ETHER_NEXT_MULTI(step, enm)  ((enm) = NULL)

/* A frame's headers, found for checksum and segmentation offload. */
struct ip; struct ip6_hdr; struct tcphdr; struct udphdr;
struct ether_extracted {
    struct ether_header *eh;
    struct ip *ip4;
    struct ip6_hdr *ip6;
    struct tcphdr *tcp;
    struct udphdr *udp;
    unsigned iphlen, tcphlen, paylen;
};
void ether_extract_headers(struct mbuf *m, struct ether_extracted *ext);
void ether_tso_cksum(struct ether_extracted *ext, int csum);

extern uint8_t etherbroadcastaddr[ETHER_ADDR_LEN];
extern uint8_t etheranyaddr[ETHER_ADDR_LEN];
char *ether_sprintf(const uint8_t *ap);
void  ether_ifattach(struct ifnet *ifp);
int   ether_output(struct ifnet *ifp, struct mbuf *m, struct sockaddr *dst,
                   struct rtentry *rt);
void  ether_input(struct ifnet *ifp, struct mbuf *m);
void  ether_ifdetach(struct ifnet *ifp);
int   ether_addmulti(struct ifreq *ifr, struct arpcom *ac);
int   ether_delmulti(struct ifreq *ifr, struct arpcom *ac);
int   ether_ioctl(struct ifnet *ifp, struct arpcom *ac, u_long cmd,
                  caddr_t data);

#endif
