#ifndef NET_H
#define NET_H

#include "types.h"

/*
 * Networking of our own. Not WfW's - see the non-goals: NetBEUI and the
 * protected-mode redirector are where the pain-to-value ratio collapses,
 * and nothing wants them. What everything wants is IP.
 *
 * The bottom of it is here: Ethernet, ARP, IPv4, ICMP and UDP. DHCP and
 * the resolver sit on the UDP, and TCP - which is most of the work by
 * itself, and has its own file - sits beside it.
 *
 * Byte order is the reason half the code here looks fussy. Everything on
 * the wire is big-endian and this processor is not, so every field that
 * crosses the boundary is swapped exactly once - and a field swapped
 * twice, or not at all, produces a packet that looks almost right.
 */

#define ETH_ALEN        6
#define ETH_HDR_LEN     14
#define ETH_MTU         1500
#define ETH_FRAME_MAX   (ETH_HDR_LEN + ETH_MTU)

#define ETH_P_IP        0x0800
#define ETH_P_ARP       0x0806

#define IP_PROTO_ICMP   1
#define IP_PROTO_TCP    6
#define IP_PROTO_UDP    17

struct net_dev {
    const char *name;
    uint8_t     mac[ETH_ALEN];
    int       (*transmit)(const uint8_t *frame, uint32_t len);
};

/* Host byte order to network and back. Named for what they do rather
   than for how, because the direction is the part that gets confused. */
static inline uint16_t hton16(uint16_t v)
{
    return (uint16_t)((v << 8) | (v >> 8));
}

static inline uint32_t hton32(uint32_t v)
{
    return ((v & 0xFFu) << 24) | ((v & 0xFF00u) << 8)
         | ((v >> 8) & 0xFF00u) | ((v >> 24) & 0xFFu);
}

#define ntoh16 hton16
#define ntoh32 hton32

/* Dotted quad to a host-order address, for the handful of literals
   this kernel needs before anything can be configured. */
#define IPV4(a, b, c, d) \
    (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | \
     ((uint32_t)(c) << 8) | (uint32_t)(d))

int  net_init(void);
void net_attach_device(struct net_dev *d);

/* D becomes the device if the current one has no address: 0 if it is. */
int  net_use_device(struct net_dev *d);
int  net_up(void);
const struct net_dev *net_device(void);

uint32_t net_ip(void);
uint32_t net_gateway(void);
uint32_t net_netmask(void);
uint32_t net_dns(void);

/*
 * The address stops being a constant here. Until DHCP ran it is
 * whatever every emulator hands out, which is useless on a real
 * network and was always meant to be replaced by this.
 */
void net_configure(uint32_t ip, uint32_t mask, uint32_t gw, uint32_t dns);

/*
 * UDP. A handler is called from interrupt context with the payload
 * still in the driver's buffer, so it copies what it wants and returns.
 */
typedef void (*udp_handler_t)(uint32_t src_ip, uint16_t src_port,
                              const uint8_t *data, uint32_t len);

int  udp_bind(uint16_t port, udp_handler_t fn);

/*
 * A multicast group received, milestone 46: its frames and datagrams let
 * in, and an IGMP report sent so that a switch or access point that
 * watches for them keeps forwarding it - again whenever one asks. 0, or
 * -1 when eight are joined already.
 */
int  net_join(uint32_t group);
void net_leave(uint32_t group);
void udp_unbind(uint16_t port);
int  udp_send(uint32_t dst_ip, uint16_t dst_port, uint16_t src_port,
              const void *data, uint32_t len);

/* DHCP, and the resolver on top of it. */
int  dhcp_configure(uint32_t timeout_ms);
int  dns_resolve(const char *name, uint32_t *out, uint32_t timeout_ms);

/*
 * TCP. See tcp.c: the calls block, so all four are for thread context,
 * and there are no file descriptors yet - a handle is a handle. A
 * negative return is the error; tcp_recv returning 0 means the peer
 * closed, which is how a reader knows a body has ended.
 */
int  tcp_init(void);
int  tcp_connect(uint32_t ip, uint16_t port, uint32_t timeout_ms);
int  tcp_connect_begin(uint32_t ip, uint16_t port);     /* a handle, at once */
int  tcp_connect_state(int handle);     /* 1 made, 0 not yet, -1 failed */
int  tcp_send(int handle, const void *data, uint32_t len, uint32_t timeout_ms);
int  tcp_recv(int handle, void *buf, uint32_t len, uint32_t timeout_ms);
int  tcp_close(int handle);

/* Retransmission timeouts taken as loss since boot, and segments resent
   for three duplicate acknowledgements. */
uint32_t tcp_timeouts(void);
uint32_t tcp_fast_retransmits(void);
void tcp_orphan_selftest(void);

/* `netdrop=N`: every Nth outgoing TCP segment with data thrown away, to
   exercise the recovery from a loss; and how many have been. */
void     net_set_drop(int every);

/* Bytes the card has received and sent since boot. */
void     net_stats(uint64_t *rx, uint64_t *tx);
uint32_t net_dropped(void);

/*
 * The passive half, added in 12.17. A listening handle is not a
 * connection: it has a port and a queue, and accept hands out ordinary
 * handles that nothing downstream can distinguish from dialled ones.
 */
int  tcp_listen(uint16_t port, int backlog);
int  tcp_accept(int handle, uint32_t *peer_ip, uint16_t *peer_port,
                uint32_t timeout_ms);
/*
 * What a connection could do right now, without doing any of it. The
 * bits are poll's own, so nothing between here and the system call has
 * to translate them - see poll.h.
 */
int  tcp_poll(int handle);
int  tcp_pending(int handle);        /* bytes waiting to be read */

int  tcp_local_port(int handle);
int  tcp_peer(int handle, uint32_t *ip, uint16_t *port);

/*
 * What the layers above IP share, so that TCP can live in its own file
 * without a second copy of the routing, the framing and the checksum.
 *
 * net_ip_start TAKES THE TRANSMIT LOCK and net_ip_send releases it: the
 * output frame is one static buffer and both a thread and an interrupt
 * send through it. Every path that starts a frame must finish it.
 */
uint8_t *net_ip_start(const uint8_t *dst_mac, uint32_t dst_ip, uint8_t proto,
                      uint32_t payload_len);
int      net_ip_send(uint32_t payload_len);

/* The one's-complement checksum with the IPv4 pseudo-header in it, which
   is what TCP and UDP both want and neither header contains. */
uint16_t net_l4_checksum(uint8_t proto, uint32_t src, uint32_t dst,
                         const void *data, uint32_t len);

/* Where a packet actually goes, which is not where it is addressed: off
   the subnet it goes to the router's MAC. A zero timeout means look in
   the ARP cache and do not wait, which is what interrupt context needs. */
int  net_route(uint32_t dst_ip, uint8_t mac_out[ETH_ALEN],
               uint32_t timeout_ms);

/* 127.x, which never leaves the machine. */
int  net_is_loopback(uint32_t ip);

/* The source address a packet to this destination will carry, which the
   pseudo-header checksum above has to agree with. */
uint32_t net_source(uint32_t dst_ip);

/* Handed a segment by ip_rx, in interrupt context, addresses already in
   host order because the IP header does not cross this boundary. */
void tcp_rx(uint32_t src_ip, uint32_t dst_ip, const uint8_t *seg,
            uint32_t len);

/* Called by the driver for every frame that arrives. Runs in interrupt
   context, so everything below it allocates nothing and waits for
   nothing. */
void net_rx(const uint8_t *frame, uint32_t len);

/* Send an ICMP echo and wait for the reply. Milliseconds, or negative
   if nothing came back - which is the only end-to-end check available
   without a peer that runs our own code. */
int  net_ping(uint32_t dst, uint32_t timeout_ms);

/* Resolve an address to a MAC, sending an ARP request if needed. */
int  net_arp_resolve(uint32_t ip, uint8_t mac_out[ETH_ALEN],
                     uint32_t timeout_ms);
/* Send a request for an address whatever the cache holds. */

void net_selftest(void);

/* A wired card's address on a normal boot, asked for from a thread. */
void net_dhcp_background(void);

/* The drivers. */
int  e1000_init(struct net_dev **out);
/* virtio-net, the card a virtual machine is given: virtio_net.c. */
int  virtio_net_init(struct net_dev **out);

/* Realtek's RTL8169, 8168/8111 and 810x, and the 8139C+ QEMU emulates:
   realtek.c, written here. And its status served from the timer. */
int  realtek_init(struct net_dev **out);
void realtek_tick(void);

#endif
