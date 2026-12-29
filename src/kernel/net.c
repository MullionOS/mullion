/*
 * net.c - Ethernet, ARP, IPv4 and ICMP.
 *
 * Enough to be addressable and to answer for itself. That is a smaller
 * claim than it sounds and a larger one than it looks: a machine that
 * replies to a ping has a working driver, working ring ownership,
 * working byte order in four places, a correct one's-complement checksum
 * and an ARP exchange that resolved - and any one of those being wrong
 * produces silence rather than a diagnosis.
 *
 * The address is negotiated now, by DHCP, which is itself a protocol on
 * top of the UDP further down this file. Until a lease arrives it is
 * whatever every emulator hands out - useless on a real network, which
 * is exactly why DHCP had to come before this stack could leave one.
 *
 * Half of this runs in interrupt context, because that is where a
 * received frame arrives. So: no allocation, no waiting, and replies
 * built in a static buffer.
 *
 * THAT BUFFER IS SHARED, and it is shared between a thread building a
 * packet and an interrupt building a reply. Nothing noticed while the
 * only senders were a ping and a DHCP request - the window is a few
 * microseconds wide and the loser is one corrupted frame, which IP is
 * entitled to lose. TCP retransmits often enough to find it, and a
 * corrupted frame there is a checksum failure the peer reports as loss.
 * So frame_start disables interrupts and frame_send restores them, and
 * every path that starts a frame must finish it.
 */

#include "net.h"
#include "wifi_kern.h"
#include "tls.h"
#include "timer.h"
#include "thread.h"
#include "io.h"
#include "serial.h"

/*
 * NO DEFAULT ADDRESS, deliberately.
 *
 * There used to be one, copied from what every emulator hands out. It
 * had to go for two reasons and the second is the one that matters. A
 * machine on somebody's real network cannot guess an address, so the
 * default was never going to be useful there. And because the default
 * happened to be exactly what the emulator's DHCP server offers, a
 * completely broken DHCP client would have produced an identical
 * result - the check would have passed on a kernel that never sent a
 * packet.
 *
 * Starting at zero means the lease is doing the work, and that a
 * failure to get one is visible rather than papered over.
 */
/* UDP ports bound at once: every UDP socket takes one, and milestone
   46's discovery answers three more - at eight, a self-test boot's
   sockets had them all and WS-Discovery and mDNS were never bound. */
#define UDP_PORTS   32

#define ARP_CACHE   8
#define ARP_REQUEST 1
#define ARP_REPLY   2

#define ICMP_ECHO_REPLY   0
#define ICMP_ECHO_REQUEST 8

struct eth_hdr {
    uint8_t  dst[ETH_ALEN];
    uint8_t  src[ETH_ALEN];
    uint16_t type;
} __attribute__((packed));

struct arp_pkt {
    uint16_t htype, ptype;
    uint8_t  hlen, plen;
    uint16_t op;
    uint8_t  sha[ETH_ALEN];
    uint32_t spa;
    uint8_t  tha[ETH_ALEN];
    uint32_t tpa;
} __attribute__((packed));

struct ip_hdr {
    uint8_t  ver_ihl;
    uint8_t  tos;
    uint16_t total_len;
    uint16_t id;
    uint16_t frag;
    uint8_t  ttl;
    uint8_t  proto;
    uint16_t checksum;
    uint32_t src;
    uint32_t dst;
} __attribute__((packed));

struct icmp_hdr {
    uint8_t  type;
    uint8_t  code;
    uint16_t checksum;
    uint16_t id;
    uint16_t seq;
} __attribute__((packed));

struct arp_entry {
    int      valid;
    uint32_t ip;
    uint8_t  mac[ETH_ALEN];
};

static void udp_rx(const struct ip_hdr *ip, const uint8_t *data,
                   uint32_t len);

static struct net_dev   *g_dev;

#define GROUPS_MAX 8
static uint32_t g_groups[GROUPS_MAX];   /* joined multicast groups */
static void igmp_report(uint32_t group);
static struct net_dev   *g_wired;       /* the card net_init found */
static struct arp_entry  g_arp[ARP_CACHE];
static uint8_t           g_out[ETH_FRAME_MAX];

static uint32_t g_ip;
static uint32_t g_mask;
static uint32_t g_gw;
static uint32_t g_dns;

struct udp_binding {
    uint16_t      port;
    udp_handler_t fn;
};

static struct udp_binding g_udp[UDP_PORTS];

/* What the ping is waiting for. Written from the interrupt, read by the
   thread that asked, so both are volatile and neither is clever. */
static volatile uint16_t g_ping_id, g_ping_seq;
static volatile int      g_ping_got;

static const uint8_t g_broadcast[ETH_ALEN] =
    { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

/* ------------------------------------------------------------------ */

/*
 * The one's-complement sum every IP protocol uses. Folding the carries
 * back in is the part that is easy to leave out, and leaving it out
 * produces a checksum that is right for short packets and wrong for
 * long ones.
 */
static uint16_t checksum(const void *data, uint32_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t sum = 0;
    uint32_t i;

    for (i = 0; i + 1 < len; i += 2)
        sum += ((uint32_t)p[i] << 8) | p[i + 1];
    if (i < len) sum += (uint32_t)p[i] << 8;

    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return (uint16_t)~sum;
}

static void mac_copy(uint8_t *dst, const uint8_t *src)
{
    int i;
    for (i = 0; i < ETH_ALEN; i++) dst[i] = src[i];
}

static int mac_eq(const uint8_t *a, const uint8_t *b)
{
    int i;
    for (i = 0; i < ETH_ALEN; i++) if (a[i] != b[i]) return 0;
    return 1;
}

uint32_t net_ip(void)      { return g_ip; }
uint32_t net_gateway(void) { return g_gw; }
uint32_t net_netmask(void) { return g_mask; }
uint32_t net_dns(void)     { return g_dns; }

void net_configure(uint32_t ip, uint32_t mask, uint32_t gw, uint32_t dns)
{
    g_ip   = ip;
    g_mask = mask;
    g_gw   = gw;
    g_dns  = dns;
}
int      net_up(void)      { return g_dev != NULL; }
const struct net_dev *net_device(void) { return g_dev; }

/* ------------------------------------------------------------------ */

/*
 * Take the transmit lock and start a frame. The flags live in a global
 * rather than being returned, which is safe for exactly one reason: the
 * store happens after the CLI inside irq_save, so nothing can run
 * between the two and no second caller can exist until frame_send.
 */
static uint64_t g_tx_flags;

static uint8_t *frame_start(const uint8_t *dst_mac, uint16_t type)
{
    struct eth_hdr *e = (struct eth_hdr *)g_out;

    g_tx_flags = irq_save();

    mac_copy(e->dst, dst_mac);
    /* A looped frame is built with no card at all - net_ip_start lets
       it through for exactly that - so there may be no address to put
       here, and the loopback queue never reads the header anyway. */
    if (g_dev) mac_copy(e->src, g_dev->mac);
    else { uint8_t z[6] = { 0 }; mac_copy(e->src, z); }
    e->type = hton16(type);
    return g_out + ETH_HDR_LEN;
}

/* Bytes in and out of the card since boot, for the Task List's graph:
   counted where every frame goes, whichever card it is. */
static volatile uint64_t g_rx_bytes, g_tx_bytes;

void net_stats(uint64_t *rx, uint64_t *tx)
{
    if (rx) *rx = g_rx_bytes;
    if (tx) *tx = g_tx_bytes;
}

static int frame_send(uint32_t len)
{
    int r = g_dev->transmit(g_out, len);

    if (r >= 0) g_tx_bytes += len;

    irq_restore(g_tx_flags);
    return r;
}

/*
 * Loopback.
 *
 * 127.0.0.1 is not a nicety here: it is what makes a listening socket
 * testable at all. Without it, checking that accept() works needs
 * somebody else's machine to connect to us, which is not a self-check -
 * and passive open is the one piece of genuinely new protocol work in
 * milestone 12.17, so it is the piece that most needs one.
 *
 * A LOOPED PACKET IS QUEUED RATHER THAN DELIVERED IN PLACE, and that is
 * the whole subtlety. Calling ip_rx from inside the send path would run
 * TCP's receive handler while the sender still holds the frame buffer
 * and the transmit lock - and TCP answers a segment with a segment, so
 * it would immediately try to send from inside a send. The queue turns
 * that recursion into iteration, which is what a real stack's softirq
 * does for the same reason.
 */
#define LOOP_QUEUE  8

static uint8_t  g_loop[LOOP_QUEUE][ETH_FRAME_MAX];
static uint32_t g_loop_len[LOOP_QUEUE];
static int      g_loop_head, g_loop_tail, g_loop_busy;
static int      g_loop_this_frame;

static int is_loopback(uint32_t ip)
{
    return (ip >> 24) == 127;
}

static void ip_rx(const uint8_t *data, uint32_t len);

static void loop_drain(void)
{
    if (g_loop_busy) return;                    /* already unwinding one */
    g_loop_busy = 1;

    while (g_loop_head != g_loop_tail) {
        uint32_t n = g_loop_len[g_loop_tail];
        int at = g_loop_tail;

        g_loop_tail = (g_loop_tail + 1) % LOOP_QUEUE;
        ip_rx(g_loop[at], n);                   /* may queue more */
    }

    g_loop_busy = 0;
}

/*
 * Fill in the Ethernet and IPv4 headers and hand back the payload. The
 * length has to be known here rather than at send time, because it is
 * inside the header the checksum covers.
 *
 * Every check that can refuse happens BEFORE the lock is taken, so a
 * NULL return means the lock was never held and the caller has nothing
 * to release.
 */
uint8_t *net_ip_start(const uint8_t *dst_mac, uint32_t dst_ip, uint8_t proto,
                      uint32_t payload_len)
{
    static uint16_t ident;
    struct ip_hdr *ip;
    uint8_t *p;

    /* A looped packet needs no card, which is what lets the socket
       checks run on a machine with no network at all. */
    g_loop_this_frame = is_loopback(dst_ip);

    if (!g_dev && !g_loop_this_frame) return NULL;
    if (ETH_HDR_LEN + sizeof(*ip) + payload_len > ETH_FRAME_MAX) return NULL;

    p = frame_start(dst_mac, ETH_P_IP);
    ip = (struct ip_hdr *)p;

    ip->ver_ihl   = 0x45;
    ip->tos       = 0;
    ip->total_len = hton16((uint16_t)(sizeof(*ip) + payload_len));
    ip->id        = hton16(++ident);
    ip->frag      = hton16(0x4000);     /* do not fragment */
    ip->ttl       = (dst_ip >> 28) == 0xE ? 255 : 64;  /* RFC 6762 11 */
    ip->proto     = proto;
    ip->checksum  = 0;
    /* A looped packet comes FROM the loopback address too, or the other
       end answers to an address that is not listening. */
    ip->src       = hton32(g_loop_this_frame ? dst_ip : g_ip);
    ip->dst       = hton32(dst_ip);
    ip->checksum  = hton16(checksum(ip, sizeof(*ip)));

    return p + sizeof(*ip);
}

/*
 * **`netdrop=N` ON THE BOOT LINE THROWS AWAY EVERY Nth TCP SEGMENT THAT
 * CARRIES DATA**, on the way out. QEMU's user network loses nothing, so
 * without it TCP's recovery from a lost segment has never run; with it a
 * print job is a test of that path. Off unless asked for.
 */
static int g_drop_every;
static uint32_t g_drop_seen, g_dropped;

void net_set_drop(int every)
{
    g_drop_every = every;
    kprintf("net: dropping every %dth outgoing TCP segment with data, "
            "as the boot line asked\n", every);
}

uint32_t net_dropped(void) { return g_dropped; }

static int drop_this(const struct ip_hdr *ip, uint32_t n)
{
    const uint8_t *tcp = (const uint8_t *)ip + sizeof(*ip);

    if (!g_drop_every || ip->proto != 6 || n < sizeof(*ip) + 20) return 0;
    if (n <= sizeof(*ip) + (uint32_t)((tcp[12] >> 4) * 4)) return 0;
    if (++g_drop_seen % (uint32_t)g_drop_every) return 0;
    g_dropped++;
    return 1;
}

int net_ip_send(uint32_t payload_len)
{
    uint32_t n = (uint32_t)sizeof(struct ip_hdr) + payload_len;

    if (g_loop_this_frame) {
        int next = (g_loop_head + 1) % LOOP_QUEUE;

        if (next != g_loop_tail) {
            uint32_t i;

            for (i = 0; i < n && i < ETH_FRAME_MAX; i++)
                g_loop[g_loop_head][i] = g_out[ETH_HDR_LEN + i];
            g_loop_len[g_loop_head] = n;
            g_loop_head = next;
        }

        /* Release the frame and the lock BEFORE anything looks at what
           was queued, because looking at it will want both. */
        irq_restore(g_tx_flags);
        loop_drain();
        return 0;
    }

    if (drop_this((const struct ip_hdr *)(g_out + ETH_HDR_LEN), n)) {
        irq_restore(g_tx_flags);
        return 0;
    }
    return frame_send(ETH_HDR_LEN + n);
}

static void arp_learn(uint32_t ip, const uint8_t *mac)
{
    int i, free_slot = -1;

    for (i = 0; i < ARP_CACHE; i++) {
        if (g_arp[i].valid && g_arp[i].ip == ip) {
            mac_copy(g_arp[i].mac, mac);
            return;
        }
        if (!g_arp[i].valid && free_slot < 0) free_slot = i;
    }

    if (free_slot < 0) free_slot = 0;    /* evict the first; nothing here
                                            needs a better policy yet */
    g_arp[free_slot].valid = 1;
    g_arp[free_slot].ip = ip;
    mac_copy(g_arp[free_slot].mac, mac);
}

static int arp_lookup(uint32_t ip, uint8_t out[ETH_ALEN])
{
    int i;

    for (i = 0; i < ARP_CACHE; i++)
        if (g_arp[i].valid && g_arp[i].ip == ip) {
            mac_copy(out, g_arp[i].mac);
            return 1;
        }
    return 0;
}

static void arp_send(uint16_t op, uint32_t target_ip,
                     const uint8_t *target_mac)
{
    struct arp_pkt *a = (struct arp_pkt *)frame_start(
        op == ARP_REQUEST ? g_broadcast : target_mac, ETH_P_ARP);

    a->htype = hton16(1);               /* Ethernet */
    a->ptype = hton16(ETH_P_IP);
    a->hlen  = ETH_ALEN;
    a->plen  = 4;
    a->op    = hton16(op);
    mac_copy(a->sha, g_dev->mac);
    a->spa   = hton32(g_ip);
    mac_copy(a->tha, op == ARP_REQUEST ? g_broadcast : target_mac);
    a->tpa   = hton32(target_ip);

    frame_send(ETH_HDR_LEN + sizeof(*a));
}

static void arp_rx(const struct arp_pkt *a)
{
    uint32_t spa = ntoh32(a->spa);
    uint32_t tpa = ntoh32(a->tpa);

    if (ntoh16(a->ptype) != ETH_P_IP || a->hlen != ETH_ALEN || a->plen != 4)
        return;

    /* Learn from anything, which is what makes a reply to our request
       land before the request's caller has to ask again. */
    arp_learn(spa, a->sha);

    if (ntoh16(a->op) == ARP_REQUEST && tpa == g_ip)
        arp_send(ARP_REPLY, spa, a->sha);
}

int net_arp_resolve(uint32_t ip, uint8_t mac_out[ETH_ALEN],
                    uint32_t timeout_ms)
{
    DWORD deadline;

    if (!g_dev) return -1;
    if (arp_lookup(ip, mac_out)) return 0;

    arp_send(ARP_REQUEST, ip, g_broadcast);

    deadline = timer_ms() + timeout_ms;
    while ((int32_t)(timer_ms() - deadline) < 0) {
        if (arp_lookup(ip, mac_out)) return 0;
        thread_sleep(1);
    }

    return -1;
}

/*
 * Where a packet goes, which is a different question from where it is
 * addressed. An address on this subnet goes to that address's own MAC;
 * anything else goes to the router's, and the router's own address
 * appears nowhere in the packet. Broadcast skips ARP entirely, which it
 * has to, because a broadcast is what a machine sends when it cannot
 * ask.
 *
 * A zero timeout means look in the cache and do not wait. That is what
 * interrupt context needs: the answer is there or the packet is not
 * sent, because waiting is not available.
 */
int net_route(uint32_t dst_ip, uint8_t mac_out[ETH_ALEN], uint32_t timeout_ms)
{
    uint32_t target;
    int i;

    /* Nowhere to go and nothing to ask: the packet never leaves. */
    if (is_loopback(dst_ip)) {
        for (i = 0; i < ETH_ALEN; i++) mac_out[i] = 0;
        return 0;
    }

    if (!g_dev) return -1;

    if (dst_ip == 0xFFFFFFFFu || dst_ip == (g_ip | ~g_mask)) {
        mac_copy(mac_out, g_broadcast);
        return 0;
    }

    /* Multicast, 224.0.0.0/4: no ARP, the MAC is 01:00:5E and the low 23
       bits of the group (RFC 1112). mDNS's 224.0.0.251 is the caller. */
    if ((dst_ip >> 28) == 0xE) {
        mac_out[0] = 0x01; mac_out[1] = 0x00; mac_out[2] = 0x5E;
        mac_out[3] = (uint8_t)((dst_ip >> 16) & 0x7F);
        mac_out[4] = (uint8_t)(dst_ip >> 8);
        mac_out[5] = (uint8_t)dst_ip;
        return 0;
    }

    target = ((dst_ip ^ g_ip) & g_mask) ? g_gw : dst_ip;

    if (arp_lookup(target, mac_out)) return 0;
    if (!timeout_ms) return -1;
    return net_arp_resolve(target, mac_out, timeout_ms);
}

/* ------------------------------------------------------------------ */

static void icmp_rx(const struct ip_hdr *ip, const uint8_t *payload,
                    uint32_t len)
{
    const struct icmp_hdr *in = (const struct icmp_hdr *)payload;

    if (len < sizeof(*in)) return;

    if (in->type == ICMP_ECHO_REPLY) {
        if (ntoh16(in->id) == g_ping_id && ntoh16(in->seq) == g_ping_seq)
            g_ping_got = 1;
        return;
    }

    if (in->type != ICMP_ECHO_REQUEST) return;

    /*
     * Echo it back. The payload is returned unchanged, which is what
     * makes a ping useful: whatever the sender put in must come back.
     */
    {
        uint8_t mac[ETH_ALEN];
        uint8_t *p;
        struct ip_hdr *oip;
        struct icmp_hdr *oicmp;
        uint32_t i;

        if (!arp_lookup(ntoh32(ip->src), mac)) return;

        p = frame_start(mac, ETH_P_IP);
        oip = (struct ip_hdr *)p;
        oicmp = (struct icmp_hdr *)(p + sizeof(*oip));

        oip->ver_ihl   = 0x45;
        oip->tos       = 0;
        oip->total_len = hton16((uint16_t)(sizeof(*oip) + len));
        oip->id        = 0;
        oip->frag      = 0;
        oip->ttl       = 64;
        oip->proto     = IP_PROTO_ICMP;
        oip->checksum  = 0;
        oip->src       = hton32(g_ip);
        oip->dst       = ip->src;
        oip->checksum  = hton16(checksum(oip, sizeof(*oip)));

        for (i = 0; i < len; i++) ((uint8_t *)oicmp)[i] = payload[i];
        oicmp->type     = ICMP_ECHO_REPLY;
        oicmp->checksum = 0;
        oicmp->checksum = hton16(checksum(oicmp, len));

        frame_send(ETH_HDR_LEN + sizeof(*oip) + len);
    }
}

int net_is_loopback(uint32_t ip) { return is_loopback(ip); }

/*
 * Which source address a packet to this destination will carry.
 *
 * Normally ours - but a looped packet comes FROM the loopback address,
 * or the other end would answer to an address nothing is listening on.
 * This exists because TCP and UDP checksum a PSEUDO-HEADER containing
 * the source address, so they have to agree with what the IP header
 * will say. Using ours while the header said 127.0.0.1 made every
 * looped packet fail its own checksum and be dropped silently, which
 * looks exactly like loopback not being implemented.
 */
uint32_t net_source(uint32_t dst_ip)
{
    return is_loopback(dst_ip) ? dst_ip : g_ip;
}

static void ip_rx(const uint8_t *data, uint32_t len)
{
    const struct ip_hdr *ip = (const struct ip_hdr *)data;
    uint32_t ihl, total;

    if (len < sizeof(*ip)) return;
    if ((ip->ver_ihl >> 4) != 4) return;

    ihl = (uint32_t)(ip->ver_ihl & 0x0F) * 4;
    total = ntoh16(ip->total_len);
    if (ihl < sizeof(*ip) || total < ihl || total > len) return;

    /* A header whose checksum does not come out zero is a header that
       was damaged, and acting on it is worse than dropping it. */
    if (checksum(ip, ihl) != 0) return;

    /*
     * Ours, or broadcast. The broadcast case is not a nicety: a DHCP
     * reply arrives addressed to 255.255.255.255 precisely because the
     * machine does not have an address yet, so dropping it would make
     * the protocol that assigns addresses impossible.
     */
    /*
     * **AND WITH NO ADDRESS YET, A UDP DATAGRAM TO ANY ADDRESS** - which
     * is the DHCP offer from every server that sends it unicast to the
     * address it is offering, ignoring the broadcast flag the request
     * set. RFC 2131 allows a server that and expects a client to take
     * it. QEMU's server broadcasts, so for a year nothing here could
     * see the drop; the ProBook's router was the first that did not,
     * and joined, sent forty-five DISCOVERs and heard nothing. Only UDP,
     * and the port decides who it was for.
     */
    {
        uint32_t dst = ntoh32(ip->dst);

        int i, joined = 0;

        for (i = 0; i < GROUPS_MAX; i++)
            if (g_groups[i] && g_groups[i] == dst) joined = 1;
        /* IGMP's question, to every host or to one group, which a joined
           group answers */
        if ((dst == IPV4(224, 0, 0, 1) || joined) && ip->proto == 2) {
            if (total - ihl >= 8 && data[ihl] == 0x11)
                for (i = 0; i < GROUPS_MAX; i++)
                    if (g_groups[i] && (dst != g_groups[i] ? !joined : 1))
                        igmp_report(g_groups[i]);
            return;
        }
        if (dst != g_ip && dst != 0xFFFFFFFFu && !is_loopback(dst) &&
            dst != (g_ip | ~g_mask) && !joined &&
            !(g_ip == 0 && ip->proto == IP_PROTO_UDP)) return;
    }

    switch (ip->proto) {
    case IP_PROTO_ICMP:
        icmp_rx(ip, data + ihl, total - ihl);
        break;
    case IP_PROTO_UDP:
        udp_rx(ip, data + ihl, total - ihl);
        break;
    case IP_PROTO_TCP:
        tcp_rx(ntoh32(ip->src), ntoh32(ip->dst), data + ihl, total - ihl);
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */

struct udp_hdr {
    uint16_t src_port;
    uint16_t dst_port;
    uint16_t length;
    uint16_t checksum;
} __attribute__((packed));

/*
 * The checksum UDP and TCP share, and the reason both of them look
 * fussier than IP's. It covers a PSEUDO-HEADER as well as the segment:
 * the source and destination addresses, the protocol and the length,
 * none of which are in either header. It is there so that a datagram
 * delivered to the wrong host or the wrong protocol fails the check
 * rather than being accepted - and it is the part everyone forgets,
 * because leaving it out still produces a plausible number.
 */
uint16_t net_l4_checksum(uint8_t proto, uint32_t src, uint32_t dst,
                         const void *data, uint32_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t sum = 0;
    uint32_t i;

    sum += (src >> 16) & 0xFFFF;
    sum += src & 0xFFFF;
    sum += (dst >> 16) & 0xFFFF;
    sum += dst & 0xFFFF;
    sum += proto;
    sum += len;

    for (i = 0; i + 1 < len; i += 2)
        sum += ((uint32_t)p[i] << 8) | p[i + 1];
    if (i < len) sum += (uint32_t)p[i] << 8;

    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return (uint16_t)~sum;
}

static void udp_rx(const struct ip_hdr *ip, const uint8_t *data, uint32_t len)
{
    const struct udp_hdr *u = (const struct udp_hdr *)data;
    uint16_t dport;
    uint32_t ulen;
    int i;

    if (len < sizeof(*u)) return;

    ulen = ntoh16(u->length);
    if (ulen < sizeof(*u) || ulen > len) return;

    /*
     * A zero checksum means the sender did not compute one, which UDP
     * over IPv4 permits. Checking it anyway would drop perfectly good
     * datagrams - and plenty of DHCP servers send exactly that.
     */
    if (u->checksum &&
        net_l4_checksum(IP_PROTO_UDP, ntoh32(ip->src), ntoh32(ip->dst),
                        u, ulen) != 0)
        return;

    dport = ntoh16(u->dst_port);

    for (i = 0; i < UDP_PORTS; i++)
        if (g_udp[i].fn && g_udp[i].port == dport) {
            g_udp[i].fn(ntoh32(ip->src), ntoh16(u->src_port),
                        data + sizeof(*u), ulen - sizeof(*u));
            return;
        }
}

/* An IGMPv2 membership report for GROUP, sent to the group, TTL 1. */
static void igmp_report(uint32_t group)
{
    uint8_t mac[ETH_ALEN], *p;
    struct ip_hdr *ip;

    if (!g_ip || net_route(group, mac, 100) != 0) return;
    p = net_ip_start(mac, group, 2, 8);
    if (!p) return;
    ip = (struct ip_hdr *)(p - sizeof(*ip));
    ip->ttl = 1;
    ip->checksum = 0;
    ip->checksum = hton16(checksum(ip, sizeof(*ip)));
    p[0] = 0x16;                        /* v2 membership report */
    p[1] = 0;
    p[2] = p[3] = 0;
    p[4] = (uint8_t)(group >> 24); p[5] = (uint8_t)(group >> 16);
    p[6] = (uint8_t)(group >> 8);  p[7] = (uint8_t)group;
    {
        uint16_t c = checksum(p, 8);

        p[2] = (uint8_t)(c >> 8);
        p[3] = (uint8_t)c;
    }
    net_ip_send(8);
}

int net_join(uint32_t group)
{
    int i, free_at = -1;

    for (i = 0; i < GROUPS_MAX; i++) {
        if (g_groups[i] == group) { igmp_report(group); return 0; }
        if (!g_groups[i] && free_at < 0) free_at = i;
    }
    if (free_at < 0) return -1;
    g_groups[free_at] = group;
    igmp_report(group);
    return 0;
}

void net_leave(uint32_t group)
{
    int i;

    for (i = 0; i < GROUPS_MAX; i++)
        if (g_groups[i] == group) g_groups[i] = 0;
}

int udp_bind(uint16_t port, udp_handler_t fn)
{
    int i;

    for (i = 0; i < UDP_PORTS; i++)
        if (g_udp[i].fn && g_udp[i].port == port) return -1;

    for (i = 0; i < UDP_PORTS; i++)
        if (!g_udp[i].fn) {
            g_udp[i].port = port;
            g_udp[i].fn   = fn;
            return 0;
        }

    return -1;
}

void udp_unbind(uint16_t port)
{
    int i;

    for (i = 0; i < UDP_PORTS; i++)
        if (g_udp[i].fn && g_udp[i].port == port) g_udp[i].fn = NULL;
}

int udp_send(uint32_t dst_ip, uint16_t dst_port, uint16_t src_port,
             const void *data, uint32_t len)
{
    const uint8_t *src = (const uint8_t *)data;
    uint8_t mac[ETH_ALEN];
    struct udp_hdr *u;
    uint32_t ulen = (uint32_t)sizeof(*u) + len;
    uint32_t i;

    if (net_route(dst_ip, mac, 1000) != 0) return -2;

    u = (struct udp_hdr *)net_ip_start(mac, dst_ip, IP_PROTO_UDP, ulen);
    if (!u) return -1;

    u->src_port = hton16(src_port);
    u->dst_port = hton16(dst_port);
    u->length   = hton16((uint16_t)ulen);
    u->checksum = 0;
    for (i = 0; i < len; i++) ((uint8_t *)u)[sizeof(*u) + i] = src[i];
    u->checksum = hton16(net_l4_checksum(IP_PROTO_UDP,
                                         net_source(dst_ip), dst_ip,
                                         u, ulen));

    return net_ip_send(ulen);
}

/* ------------------------------------------------------------------ */

void net_rx(const uint8_t *frame, uint32_t len)
{
    const struct eth_hdr *e = (const struct eth_hdr *)frame;
    uint16_t type;

    if (!g_dev || len < ETH_HDR_LEN) return;
    g_rx_bytes += len;

    /* Ours or broadcast; the card was told to accept both and nothing
       else, but a filter in software costs nothing and a card in
       promiscuous mode by accident is a real thing. */
    if (!mac_eq(e->dst, g_dev->mac) && !mac_eq(e->dst, g_broadcast)) {
        /* or a multicast group joined, 01:00:5e and its low 23 bits */
        int i, ok = 0;

        if (e->dst[0] == 0x01 && e->dst[1] == 0x00 && e->dst[2] == 0x5e)
            for (i = 0; i < GROUPS_MAX; i++)
                if (g_groups[i]
                    && e->dst[3] == ((g_groups[i] >> 16) & 0x7F)
                    && e->dst[4] == ((g_groups[i] >> 8) & 0xFF)
                    && e->dst[5] == (g_groups[i] & 0xFF)) ok = 1;
        if (!ok) return;
    }

    type = ntoh16(e->type);

    if (type == ETH_P_ARP && len >= ETH_HDR_LEN + sizeof(struct arp_pkt))
        arp_rx((const struct arp_pkt *)(frame + ETH_HDR_LEN));
    else if (type == ETH_P_IP)
        ip_rx(frame + ETH_HDR_LEN, len - ETH_HDR_LEN);
}

/* ------------------------------------------------------------------ */

int net_ping(uint32_t dst, uint32_t timeout_ms)
{
    static uint16_t seq;
    uint8_t mac[ETH_ALEN];
    uint8_t *p;
    struct ip_hdr *ip;
    struct icmp_hdr *icmp;
    DWORD start, deadline;
    uint32_t payload = 32;
    uint32_t i;

    if (!g_dev) return -1;
    if (net_arp_resolve(dst, mac, 1000) != 0) return -2;

    g_ping_id  = 0x1311;
    g_ping_seq = ++seq;
    g_ping_got = 0;

    p = frame_start(mac, ETH_P_IP);
    ip = (struct ip_hdr *)p;
    icmp = (struct icmp_hdr *)(p + sizeof(*ip));

    ip->ver_ihl   = 0x45;
    ip->tos       = 0;
    ip->total_len = hton16((uint16_t)(sizeof(*ip) + sizeof(*icmp) + payload));
    ip->id        = hton16(seq);
    ip->frag      = 0;
    ip->ttl       = 64;
    ip->proto     = IP_PROTO_ICMP;
    ip->checksum  = 0;
    ip->src       = hton32(g_ip);
    ip->dst       = hton32(dst);
    ip->checksum  = hton16(checksum(ip, sizeof(*ip)));

    icmp->type     = ICMP_ECHO_REQUEST;
    icmp->code     = 0;
    icmp->checksum = 0;
    icmp->id       = hton16(g_ping_id);
    icmp->seq      = hton16(g_ping_seq);
    for (i = 0; i < payload; i++)
        ((uint8_t *)icmp)[sizeof(*icmp) + i] = (uint8_t)('a' + (i % 26));

    icmp->checksum = hton16(checksum(icmp, sizeof(*icmp) + payload));

    start = timer_ms();
    if (frame_send(ETH_HDR_LEN + sizeof(*ip) + sizeof(*icmp) + payload) != 0)
        return -3;

    deadline = start + timeout_ms;
    while (!g_ping_got && (int32_t)(timer_ms() - deadline) < 0)
        thread_sleep(1);

    if (!g_ping_got) return -4;
    return (int)(timer_ms() - start);
}

/*
 * A card that arrives after boot - the Wi-Fi stack attaches once its
 * firmware has loaded, long after net_init. It becomes the device when
 * there is none, which is every machine without a wired card the e1000
 * driver knows.
 */
void net_attach_device(struct net_dev *d)
{
    if (g_dev) {
        kprintf("net: %s found, %s stays the device\n", d->name,
                g_dev->name);
        return;
    }
    g_dev = d;
    kprintf("net: %s is the device, no address until DHCP runs\n",
            d->name);
}

/*
 * **A CARD WITH A LINK TAKES OVER FROM ONE WITHOUT AN ADDRESS**, found
 * December 2026 on the EliteBook: em(4) gave its built-in I219 the place
 * at boot, the cable was never plugged in, and the Wi-Fi joined and then
 * asked for an address through the wire - so from milestone 38 on the
 * machine had no network at all and nothing said why. Wi-Fi asks for the
 * place when its link comes up; it is given while the device it would
 * replace has no address, and refused once one has, so a machine on a
 * wire keeps the wire. 0 when D is the device afterwards.
 */
int net_use_device(struct net_dev *d)
{
    uint64_t f;
    int i;

    if (g_dev == d) return 0;
    f = irq_save();
    if (g_ip) {
        irq_restore(f);
        return -1;
    }
    kprintf("net: %s has a link and %s has no address, so %s is the "
            "device\n", d->name, g_dev ? g_dev->name : "nothing", d->name);
    g_dev = d;
    for (i = 0; i < ARP_CACHE; i++) g_arp[i].valid = 0;
    irq_restore(f);
    return 0;
}

int net_init(void)
{
    int i;

    for (i = 0; i < ARP_CACHE; i++) g_arp[i].valid = 0;

    if (e1000_init(&g_dev) != 0 || !g_dev) {
        /* Not the 82540 e1000.c drives: a virtual machine's virtio-net,
           or a card OpenBSD's em(4) does, which attaches through the
           BSD glue and calls net_attach_device itself - see wired.c. */
        g_dev = NULL;
        if ((virtio_net_init(&g_dev) != 0 || !g_dev) &&
            (g_dev = NULL, realtek_init(&g_dev) != 0 || !g_dev) &&
            (g_dev = NULL, wired_attach() != 0 || !g_dev)) {
            kprintf("net: no network card found\n");
            g_dev = NULL;
            return -1;
        }
    }
    g_wired = g_dev;

    kprintf("net: %s, no address until DHCP runs\n", g_dev->name);
    return 0;
}

/* ------------------------------------------------------------------ */

static void show_ip(const char *label, uint32_t ip)
{
    kprintf("net: %s %u.%u.%u.%u\n", label,
            (ip >> 24) & 0xFF, (ip >> 16) & 0xFF,
            (ip >> 8) & 0xFF, ip & 0xFF);
}

/*
 * **A WIRED CARD TAKES AN ADDRESS ON EVERY BOOT**, which until 19.3 only a
 * self-test boot did - DHCP lived in net_selftest, and Wi-Fi asks for its
 * own when its link comes up. So a normal boot on a wire had no address,
 * and anything but the virtual router - which QEMU answers ARP for
 * whoever asks - was unreachable: the first print to a printer on the
 * LAN never left the machine. Asked from a thread so the desktop is not
 * kept waiting, and again, less and less often, while there is no lease:
 * the cable may be plugged in later.
 */
static void dhcp_thread(void *arg)
{
    uint32_t wait = 2000;

    (void)arg;
    /* and stops asking once another card has taken the place */
    while (!g_ip && g_dev == g_wired) {
        if (dhcp_configure(5000) == 0) {
            show_ip("wired address", g_ip);
            break;
        }
        thread_sleep(wait);
        if (wait < 60000) wait *= 2;
    }
    thread_exit();
}

void net_dhcp_background(void)
{
    /* Only the card net_init found: Wi-Fi runs its own DHCP on link up,
       and two at once would answer each other's offers. */
    if (!g_dev || g_dev != g_wired || g_ip) return;
    if (!thread_create("dhcp", dhcp_thread, NULL, 16384))
        kprintf("net: no thread to ask for an address\n");
}

/* Case-insensitive substring search, which is what an HTTP header name
   wants and is the whole of the string handling needed here. */
static int mem_find(const uint8_t *hay, uint32_t n, const char *needle)
{
    uint32_t i, j;

    for (i = 0; i < n; i++) {
        for (j = 0; needle[j]; j++) {
            uint8_t a, b;

            if (i + j >= n) return -1;
            a = hay[i + j];
            b = (uint8_t)needle[j];
            if (a >= 'A' && a <= 'Z') a = (uint8_t)(a + 32);
            if (b >= 'A' && b <= 'Z') b = (uint8_t)(b + 32);
            if (a != b) break;
        }
        if (!needle[j]) return (int)i;
    }

    return -1;
}

static uint32_t decimal_at(const uint8_t *p, uint32_t n)
{
    uint32_t v = 0, i = 0;

    while (i < n && p[i] == ' ') i++;
    while (i < n && p[i] >= '0' && p[i] <= '9') {
        v = v * 10 + (uint32_t)(p[i] - '0');
        i++;
    }

    return v;
}

/*
 * One HTTP GET, and the only check available of whether TCP did its
 * actual job. A ping proves a packet went out and came back; TCP
 * promises something quite different - that every byte arrives, once,
 * in order - and the check has to be of that promise rather than of
 * connectivity.
 *
 * So the test is not "some bytes came back". It is that the body is
 * EXACTLY as long as the server said it would be, which cannot happen
 * unless the handshake, the sequencing, the acknowledgements, the
 * window and the close were all right. Content-Length is the server's
 * own statement of what it sent, written before we received any of it.
 *
 * HTTP/1.0 with Connection: close is chosen for the same reason: the
 * end of the body is the server's FIN, so a clean zero out of tcp_recv
 * is part of what is being tested rather than an incidental detail.
 *
 * Returns the body length, or -1 for could not get there and -2 for got
 * there and the answer was wrong. The caller cares about the
 * difference: an unreachable host is not a broken kernel and a short
 * body is.
 */
/*
 * The same fetch over either transport. Keeping one routine rather than
 * two is the point: when the HTTPS check passes and the HTTP one does
 * too, the only difference between them is TLS, so the comparison says
 * something.
 */
static int g_use_tls;

static int x_connect(uint32_t a, uint16_t port, const char *host, uint32_t t)
{
    return g_use_tls ? tls_connect(a, port, host, t) : tcp_connect(a, port, t);
}

static int x_send(int h, const void *d, uint32_t n, uint32_t t)
{
    return g_use_tls ? tls_send(h, d, n, t) : tcp_send(h, d, n, t);
}

static int x_recv(int h, void *d, uint32_t n, uint32_t t)
{
    return g_use_tls ? tls_recv(h, d, n, t) : tcp_recv(h, d, n, t);
}

static void x_close(int h)
{
    if (g_use_tls) tls_close(h); else tcp_close(h);
}

static int http_fetch(uint32_t addr, uint16_t port, const char *host,
                      const char *req, uint32_t reqlen)
{
    static uint8_t head[2048];      /* enough for the headers; the body is
                                       counted rather than kept */
    static uint8_t chunk[512];
    uint32_t kept = 0, got = 0, body, claimed;
    int h, n, i, at;

    g_use_tls = (port == 443);

    h = x_connect(addr, port, host, 15000);
    if (h < 0) {
        if (g_use_tls) {
            kprintf("net: TLS did not connect: %s\n", tls_error());
            /* reached, and then refused: a broken handshake or a chain
               that does not verify, and never "could not reach" */
            if (tls_reached()) return -2;
        } else
            kprintf("net: no TCP connection to port %u (%d)\n", port, h);
        return -1;
    }

    n = x_send(h, req, reqlen, 5000);
    if (n != (int)reqlen) {
        kprintf("net: sent %d of %u request bytes\n", n, reqlen);
        x_close(h);
        return -2;
    }

    for (;;) {
        n = x_recv(h, chunk, (uint32_t)sizeof(chunk), 15000);
        if (n == 0) break;                  /* their FIN: the body ended */
        if (n < 0) {
            kprintf("net: read failed (%d) after %u bytes%s%s\n", n, got,
                    g_use_tls ? ": " : "", g_use_tls ? tls_error() : "");
            x_close(h);
            return -2;
        }

        for (i = 0; i < n; i++)
            if (kept < sizeof(head)) head[kept++] = chunk[i];
        got += (uint32_t)n;
    }

    x_close(h);

    if (mem_find(head, kept, "HTTP/1.") != 0 ||
        (mem_find(head, kept < 16 ? kept : 16, " 200 ") < 0 &&
         mem_find(head, kept < 16 ? kept : 16, " 206 ") < 0)) {
        kprintf("net: no HTTP 200 or 206 in %u bytes\n", got);
        return -2;
    }

    at = mem_find(head, kept, "\r\n\r\n");
    if (at < 0) {
        kprintf("net: the HTTP headers never ended\n");
        return -2;
    }
    body = got - (uint32_t)at - 4;

    at = mem_find(head, kept, "content-length:");
    if (at < 0) {
        /*
         * Nothing to check against. Cloudflare answers a close-delimited
         * request this way, which is legal and useless here - so this
         * reports rather than passing, because a check with no
         * falsifiable claim in it is not a check.
         */
        kprintf("net: no Content-Length, so %u bytes prove nothing\n", body);
        return -2;
    }
    claimed = decimal_at(head + at + 15, kept - (uint32_t)at - 15);

    if (body != claimed) {
        kprintf("net: the server sent %u bytes of body and %u arrived\n",
                claimed, body);
        return -2;
    }

    return (int)body;
}

/*
 * Two fetches, because they prove different things.
 *
 * The first is small and exact. A Range request is what gets a
 * Content-Length out of a server that would otherwise just close the
 * connection and leave the length implied - and an implied length is
 * one this check could not have been wrong about.
 *
 * The second is a hundred and thirty-odd kilobytes, which is the only
 * way to reach the paths that a page-sized response never touches: the
 * receive buffer filling, a zero window going out, and the update that
 * takes it back. Those are where a TCP quietly stops rather than fails,
 * so a check that never fills a buffer is a check that has not looked.
 */
/*
 * And the same page over HTTPS, which is what milestone 12.12 exists for.
 *
 * What passing this means is worth stating exactly, because it is more
 * than "the bytes came back". The body still has to match the server's
 * own Content-Length, so everything TCP promised is still being checked
 * - but underneath that, an X25519 exchange agreed a secret with a
 * machine on the other side of the internet, a key schedule derived
 * eight secrets from it that both ends computed independently and
 * neither transmitted, every byte after the ServerHello was
 * authenticated as well as encrypted, and a chain of RSA signatures was
 * followed from a certificate naming this host up to a certificate
 * authority compiled into the kernel. Any one of those being wrong
 * gives no bytes at all rather than wrong bytes, which is the one place
 * cryptography is easier to test than everything else in this project.
 */
static void tls_check(uint32_t addr)
{
    static const char req[] =
        "GET / HTTP/1.0\r\n"
        "Host: example.com\r\n"
        "Range: bytes=0-\r\n"
        "User-Agent: Mullion\r\n"
        "Connection: close\r\n"
        "\r\n";
    DWORD started = timer_ms();
    int n;

    n = http_fetch(addr, 443, "example.com", req, (uint32_t)sizeof(req) - 1);

    if (n == -2) {
        kprintf("net: HTTPS FAILED\n");
        return;
    }
    if (n < 0) {
        kprintf("net: could not reach example.com over TLS, not checked\n");
        return;
    }

    kprintf("net: TLS OK, %d bytes over HTTPS in %u ms\n",
            n, (unsigned)(timer_ms() - started));
}

/*
 * **WHERE THE UPDATER WILL FETCH FROM**, which is the reason for these
 * two. github.com serves an elliptic-curve certificate to a client that
 * can take one and an RSA one to a client like this, whose chain runs to
 * USERTrust RSA - and two of its three signatures are SHA-384, which is
 * why sha512.c exists. A release's files come from a second host, whose
 * chain is Let's Encrypt's under ISRG Root X1. Measured with openssl
 * offering exactly what tls.c offers, December 2026.
 *
 * The first is a whole fetch, held to its Content-Length like the others.
 * The second answers 404 at its root, so for it the handshake is the
 * check: tls_connect succeeds only once the chain has verified.
 */
static void github_check(void)
{
    static const char req[] =
        "GET /robots.txt HTTP/1.0\r\n"
        "Host: github.com\r\n"
        "User-Agent: Mullion\r\n"
        "Connection: close\r\n"
        "\r\n";
    static const char assets[] = "release-assets.githubusercontent.com";
    uint32_t addr;
    int n, h;

    if (dns_resolve("github.com", &addr, 3000) != 0) {
        kprintf("net: no address for github.com, not checked\n");
        return;
    }
    n = http_fetch(addr, 443, "github.com", req, (uint32_t)sizeof(req) - 1);
    if (n == -2) {
        kprintf("net: github.com over HTTPS FAILED\n");
        return;
    }
    if (n < 0) {
        kprintf("net: could not reach github.com over TLS, not checked\n");
        return;
    }
    kprintf("net: github.com OK, %d bytes over a SHA-384 chain\n", n);

    if (dns_resolve(assets, &addr, 3000) != 0) {
        kprintf("net: no address for %s, not checked\n", assets);
        return;
    }
    h = tls_connect(addr, 443, assets, 15000);
    if (h < 0) {
        if (tls_reached())
            kprintf("net: %s did not verify: %s, FAILED\n", assets, tls_error());
        else
            kprintf("net: could not reach %s, not checked\n", assets);
        return;
    }
    tls_close(h);
    kprintf("net: %s OK, its chain verified\n", assets);
}

static void tcp_check(uint32_t example_addr)
{
    static const char small[] =
        "GET / HTTP/1.0\r\n"
        "Host: example.com\r\n"
        "Range: bytes=0-\r\n"
        "User-Agent: Mullion\r\n"
        "Connection: close\r\n"
        "\r\n";
    static const char large[] =
        "GET /debian/dists/stable/Release HTTP/1.0\r\n"
        "Host: deb.debian.org\r\n"
        "User-Agent: Mullion\r\n"
        "Connection: close\r\n"
        "\r\n";
    uint32_t addr;
    DWORD started;
    int n;

    n = http_fetch(example_addr, 80, "example.com",
                   small, (uint32_t)sizeof(small) - 1);
    if (n == -2) {
        kprintf("net: TCP FAILED\n");
        return;
    }
    if (n < 0) {
        kprintf("net: could not reach example.com over TCP, not checked\n");
        return;
    }

    kprintf("net: TCP OK, %d bytes and the server said %d\n", n, n);

    /*
     * And the large one. Unreachable is not a failure - it is a second
     * third party and this is a boot check - but reachable and wrong is.
     */
    if (dns_resolve("deb.debian.org", &addr, 3000) != 0) {
        kprintf("net: no address for the large transfer, not checked\n");
        return;
    }

    started = timer_ms();
    n = http_fetch(addr, 80, "deb.debian.org",
                   large, (uint32_t)sizeof(large) - 1);
    if (n == -2) {
        kprintf("net: the large transfer went wrong, FAILED\n");
        return;
    }
    if (n < 0) {
        kprintf("net: could not reach the large transfer, not checked\n");
        return;
    }

    /* The elapsed time is not a pass condition - it is somebody else's
       server over somebody else's network - but it is the first
       throughput figure this project has, and worth printing. */
    kprintf("net: %d bytes in one stream in %u ms, window and all\n",
            n, (unsigned)(timer_ms() - started));

    tls_check(example_addr);
    github_check();
}

void net_selftest(void)
{
    uint8_t mac[ETH_ALEN];
    uint32_t addr;
    int ms;

    if (!g_dev) {
        kprintf("net: no card, network check skipped\n");
        return;
    }

    /*
     * DHCP first, because everything after it depends on the answer and
     * because it is the self-contained proof that UDP works: every
     * virtual network has a server that always replies, so this check
     * needs nothing outside the machine.
     */
    if (dhcp_configure(3000) != 0) {
        kprintf("net: DHCP got no lease, FAILED\n");
        return;
    }

    show_ip("address", net_ip());
    show_ip("netmask", net_netmask());
    show_ip("gateway", net_gateway());
    show_ip("resolver", net_dns());

    if (!net_ip() || !net_gateway()) {
        kprintf("net: the lease was missing something, FAILED\n");
        return;
    }

    /*
     * ARP first, and separately, because it is the half that can fail
     * on its own. A ping that times out says nothing about whether the
     * request was even addressed correctly.
     */
    if (net_arp_resolve(g_gw, mac, 2000) != 0) {
        kprintf("net: no ARP reply from the gateway, FAILED\n");
        return;
    }

    kprintf("net: gateway is %02x:%02x:%02x:%02x:%02x:%02x\n",
            mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    /*
     * Then the round trip. This is the first thing in the project that
     * depends on something outside the machine agreeing with it, and
     * everything has to be right at once for it to come back: ring
     * ownership in both directions, four byte-order conversions, and
     * two one's-complement checksums.
     */
    ms = net_ping(g_gw, 2000);
    if (ms < 0) {
        kprintf("net: ping got no reply (%d), FAILED\n", ms);
        return;
    }

    kprintf("net: selftest OK, ping replied in %d ms\n", ms);

    /*
     * And the resolver, which is the one check here that depends on the
     * world outside the emulator. A machine with no route to a real DNS
     * server is not a broken kernel, so this reports and does not fail -
     * what it proves when it works is UDP to an address that had to be
     * routed through the gateway, which nothing else here does.
     */
    if (dns_resolve("example.com", &addr, 3000) != 0) {
        kprintf("net: no DNS answer, so no route out; TCP not checked\n");
        return;
    }

    show_ip("resolved example.com to", addr);

    /*
     * TCP, and note what the resolver above has just bought: it proves
     * there IS a route to the outside. So a TCP failure after it cannot
     * be blamed on the network, and this check is allowed to FAIL where
     * the DNS one only shrugs.
     */
    tcp_check(addr);
}
