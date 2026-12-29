/*
 * struct ifnet, as much of it as net80211 and the Intel drivers touch.
 *
 * There is one network interface stack here already - net.c, which
 * takes Ethernet frames through a `struct net_dev` - and this is not a
 * second one. An ifnet is the BSD side of one Wi-Fi card: if_input hands
 * the Ethernet frames net80211 produces to net_rx, and frames from net.c
 * are queued on if_snd and started with if_start.
 *
 * Copyright (c) 2026 the Mullion authors. MIT licence, as the tree.
 */
#ifndef WIFI_NET_IF_H
#define WIFI_NET_IF_H

#include "bsd.h"
#include <sys/queue.h>
#include <sys/mbuf.h>

#define IFNAMSIZ 16

#define IFF_UP          0x1
#define IFF_BROADCAST   0x2
#define IFF_DEBUG       0x4
#define IFF_LOOPBACK    0x8
#define IFF_POINTOPOINT 0x10
#define IFF_STATICARP   0x20
#define IFF_RUNNING     0x40
#define IFF_NOARP       0x80
#define IFF_PROMISC     0x100
#define IFF_ALLMULTI    0x200
#define IFF_OACTIVE     0x400
#define IFF_SIMPLEX     0x800
#define IFF_LINK0       0x1000
#define IFF_LINK1       0x2000
#define IFF_LINK2       0x4000
#define IFF_MULTICAST   0x8000

#define IFCAP_CSUM_IPv4  0x1
#define IFCAP_CSUM_TCPv4 0x2
#define IFCAP_CSUM_UDPv4 0x4
#define IFCAP_VLAN_MTU  0x10
#define IFCAP_VLAN_HWTAGGING 0x20
#define IFCAP_CSUM_TCPv6 0x80
#define IFCAP_CSUM_UDPv6 0x100
#define IFCAP_TSOv4      0x1000
#define IFCAP_TSOv6      0x2000

#define IFXF_MPSAFE      0x1
#define IFXF_MBUF_64BIT  0x2000

#define LINK_STATE_UNKNOWN      0
#define LINK_STATE_INVALID      1
#define LINK_STATE_DOWN         2
#define LINK_STATE_KALIVE_DOWN  3
#define LINK_STATE_UP           4
#define LINK_STATE_HALF_DUPLEX  5
#define LINK_STATE_FULL_DUPLEX  6
#define LINK_STATE_IS_UP(s) \
    ((s) >= LINK_STATE_UP || (s) == LINK_STATE_UNKNOWN)

#define IF_WIRELESS_DEFAULT_PRIORITY 4
#define IFQ_MAXLEN 256
#define IF_Mbps(x) ((uint64_t)(x) * 1000ULL * 1000ULL)

/* The send queue: a list, a length bound, and the "busy" flag. */
struct ifqueue {
    struct mbuf_list ifq_list;
    unsigned         ifq_maxlen;
    int              ifq_oactive;
    unsigned         ifq_qdrops;
    unsigned         ifq_errors;
    struct ifnet    *ifq_if;      /* set by if_attach */
    void            *ifq_softc;   /* a multi-queue driver's ring */
};

/* The receive side: em(4) hands what it took to ifiq_input. */
struct ifiqueue {
    struct ifnet    *ifiq_if;
    void            *ifiq_softc;
};

/* A driver's queues, which igc(4) attaches as many of as it has vectors:
   one here (sys/intrmap.h), so they are if_snd and if_rcv themselves. */
#define IF_MAX_VECTORS  16

struct ifnet;
struct sockaddr_dl;

struct ifnet {
    void          *if_softc;
    char           if_xname[IFNAMSIZ];
    int            if_flags;
    int            if_xflags;
    int            if_timer;
    int            if_link_state;
    uint64_t       if_baudrate;
    int            if_hardmtu;
    int            if_mtu;
    int            if_hdrlen;
    uint8_t        if_priority;
    uint32_t       if_capabilities;
    struct ifqueue if_snd;
    struct ifiqueue if_rcv;
    void          *if_bpf;
    struct sockaddr_dl *if_sadl;
    uint64_t       if_ipackets, if_ierrors, if_opackets, if_oerrors;
    uint64_t       if_ibytes, if_obytes, if_imcasts, if_omcasts;
    uint64_t       if_collisions, if_iqdrops, if_noproto;
    void         (*if_start)(struct ifnet *);
    void         (*if_qstart)(struct ifqueue *);  /* em(4) starts this way */
    int          (*if_ioctl)(struct ifnet *, u_long, caddr_t);
    void         (*if_watchdog)(struct ifnet *);
    int          (*if_output)(struct ifnet *, struct mbuf *,
                              struct sockaddr *, struct rtentry *);
    int          (*if_wantedxflags);
    void          *if_mullion;  /* the net_dev this card presents */
    struct ifqueue  *if_ifq_one[1], **if_ifqs;
    struct ifiqueue *if_iq_one[1],  **if_iqs;
};

static inline void if_attach_queues(struct ifnet *ifp, unsigned n)
{
    (void)n;                            /* one, by intrmap */
    ifp->if_ifq_one[0] = &ifp->if_snd;
    ifp->if_ifqs = ifp->if_ifq_one;
}

static inline void if_attach_iqueues(struct ifnet *ifp, unsigned n)
{
    (void)n;
    ifp->if_iq_one[0] = &ifp->if_rcv;
    ifp->if_iqs = ifp->if_iq_one;
}

/* What a routing socket would have been told on a join. */
struct if_ieee80211_data {
    uint8_t  ifie_channel;
    uint8_t  ifie_nwid_len;
    uint32_t ifie_flags;
    uint32_t ifie_xflags;
    uint8_t  ifie_nwid[32];
    uint8_t  ifie_addr[6];
};
void rtm_80211info(struct ifnet *ifp, struct if_ieee80211_data *ifie);

void if_attach(struct ifnet *ifp);
int  if_setlladdr(struct ifnet *ifp, const uint8_t *lladdr);
void if_attachhead(struct ifnet *ifp);
void if_detach(struct ifnet *ifp);
void if_deactivate(struct ifnet *ifp);
void if_addgroup(struct ifnet *ifp, const char *grp);
void if_input(struct ifnet *ifp, struct mbuf_list *ml);
int  if_enqueue(struct ifnet *ifp, struct mbuf *m);
void if_start(struct ifnet *ifp);
void if_link_state_change(struct ifnet *ifp);
void if_counters_alloc(struct ifnet *ifp);

void         ifq_init_maxlen(struct ifqueue *q, unsigned maxlen);
int          ifq_enqueue(struct ifqueue *q, struct mbuf *m);
struct mbuf *ifq_dequeue(struct ifqueue *q);
void         ifq_purge(struct ifqueue *q);
#define ifq_set_maxlen(q, n)  ((q)->ifq_maxlen = (n))
#define ifq_set_oactive(q)    ((q)->ifq_oactive = 1)
#define ifq_clr_oactive(q)    ((q)->ifq_oactive = 0)
#define ifq_is_oactive(q)     ((q)->ifq_oactive)
#define ifq_empty(q)          ((q)->ifq_list.ml_len == 0)
#define ifq_len(q)            ((q)->ifq_list.ml_len)
#define ifq_restart(q)        do { } while (0)

/*
 * A receive ring's accounting, which em(4) fills its ring through: how
 * many descriptors may hold a buffer at once. OpenBSD adjusts that number
 * between a low and a high water mark by how busy the machine is; here
 * it is the high mark throughout, which is the right answer for a
 * machine with nothing else to give the memory to.
 */
struct if_rxring {
    unsigned rxr_alive, rxr_lwm, rxr_hwm, rxr_cwm;
};
void     if_rxr_init(struct if_rxring *r, unsigned lwm, unsigned hwm);
unsigned if_rxr_get(struct if_rxring *r, unsigned max);
#define  if_rxr_put(r, n)      ((r)->rxr_alive -= (n))
#define  if_rxr_inuse(r)       ((r)->rxr_alive)
#define  if_rxr_cwm(r)         ((r)->rxr_cwm)
#define  if_rxr_livelocked(r)  do { } while (0)
#define  if_rxr_needrefill(r)  ((r)->rxr_alive < (r)->rxr_lwm)
struct if_rxrinfo;
int      if_rxr_ioctl(struct if_rxrinfo *, const char *, unsigned, struct if_rxring *);
/* The rings described to an ioctl nothing here sends. */
struct if_rxring_info {
    char             ifr_name[16];
    unsigned         ifr_size;
    struct if_rxring ifr_info;
};
static inline int if_rxr_info_ioctl(struct if_rxrinfo *ifri, unsigned n,
                                    struct if_rxring_info *r)
{
    (void)ifri; (void)n; (void)r;
    return 0;
}
void     intr_barrier(void *cookie);
int      ifiq_input(struct ifiqueue *q, struct mbuf_list *ml);
#define  ifq_barrier(q)        do { } while (0)

/* An SFP module's pages, asked by an ioctl nothing here sends. */
#define IFSFF_ADDR_EEPROM 0xa0
#define IFSFF_ADDR_DDM    0xa2
struct if_sffpage {
    char    sff_ifname[IFNAMSIZ];
    uint8_t sff_addr, sff_page;
    uint8_t sff_data[256];
};

/* The ioctl numbers net80211's own ioctl knows; the requests are made
   here by a direct call rather than through a socket. */
struct ifreq {
    char ifr_name[IFNAMSIZ];
    union { int ifru_flags; caddr_t ifru_data; uint64_t ifru_media;
            int ifru_mtu; } ifr_ifru;
};
struct ifmediareq {
    char      ifm_name[IFNAMSIZ];
    uint64_t  ifm_current, ifm_mask, ifm_status, ifm_active;
    int       ifm_count;
    uint64_t *ifm_ulist;
};
#define ifr_flags ifr_ifru.ifru_flags
#define ifr_data  ifr_ifru.ifru_data
#define ifr_media ifr_ifru.ifru_media
#define ifr_mtu   ifr_ifru.ifru_mtu

#define _IOC(inout, group, num, len) \
    ((unsigned long)((inout) | (((len) & 0x1fff) << 16) | ((group) << 8) | (num)))
#define IOC_VOID  0x20000000UL
#define IOC_OUT   0x40000000UL
#define IOC_IN    0x80000000UL
#define IOC_INOUT (IOC_IN | IOC_OUT)
#define _IO(g, n)      _IOC(IOC_VOID, (g), (n), 0)
#define _IOR(g, n, t)  _IOC(IOC_OUT, (g), (n), sizeof(t))
#define _IOW(g, n, t)  _IOC(IOC_IN, (g), (n), sizeof(t))
#define _IOWR(g, n, t) _IOC(IOC_INOUT, (g), (n), sizeof(t))
#define SIOCSIFADDR  _IOW('i', 12, struct ifreq)
#define SIOCSIFFLAGS _IOW('i', 16, struct ifreq)
#define SIOCADDMULTI _IOW('i', 49, struct ifreq)
#define SIOCDELMULTI _IOW('i', 50, struct ifreq)
#define SIOCSIFMEDIA _IOWR('i', 55, struct ifreq)
#define SIOCGIFMEDIA _IOWR('i', 56, struct ifreq)
#define SIOCSIFMTU   _IOW('i', 127, struct ifreq)
#define SIOCGIFRXR   _IOW('i', 170, struct ifreq)
#define SIOCGIFSFFPAGE _IOWR('i', 57, struct if_sffpage)

#endif
