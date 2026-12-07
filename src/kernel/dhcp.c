/*
 * dhcp.c - asking the network what our address is.
 *
 * Until this ran, the address was whatever every emulator hands out.
 * That works in a virtual machine and is useless on a real network,
 * which makes this the first piece of the stack that is actually
 * required rather than convenient - a machine on somebody's LAN has no
 * way to guess an address, a netmask, a router or a resolver, and
 * guessing wrong is indistinguishable from having no network at all.
 *
 * The protocol is older than it looks. A DHCP packet IS a BOOTP packet -
 * the same 236-byte fixed layout from 1985, with a four-byte magic
 * number after it and everything modern squeezed into options. The
 * fields that are obviously vestigial are vestigial, and still have to
 * be right.
 *
 * Four messages: DISCOVER to nobody in particular, OFFER back, REQUEST
 * for the address offered, ACK to confirm it. The REQUEST is broadcast
 * too, and that is deliberate rather than lazy - it tells every other
 * server on the network that their offers were declined.
 */

#include "net.h"
#include "timer.h"
#include "thread.h"
#include "serial.h"

#define DHCP_SERVER_PORT 67
#define DHCP_CLIENT_PORT 68

#define BOOTREQUEST      1
#define BOOTREPLY        2

#define DHCP_DISCOVER    1
#define DHCP_OFFER       2
#define DHCP_REQUEST     3
#define DHCP_ACK         5
#define DHCP_NAK         6

#define OPT_SUBNET       1
#define OPT_ROUTER       3
#define OPT_DNS          6
#define OPT_REQUESTED_IP 50
#define OPT_MSG_TYPE     53
#define OPT_SERVER_ID    54
#define OPT_PARAM_LIST   55
#define OPT_END          255

#define DHCP_MAGIC       0x63825363u

struct dhcp_pkt {
    uint8_t  op, htype, hlen, hops;
    uint32_t xid;
    uint16_t secs, flags;
    uint32_t ciaddr, yiaddr, siaddr, giaddr;
    uint8_t  chaddr[16];
    uint8_t  sname[64];
    uint8_t  file[128];
    uint32_t magic;
    uint8_t  options[312];
} __attribute__((packed));

/* What the handler found, read by the thread that is waiting. */
static volatile int      g_got_type;
static volatile uint32_t g_offered, g_server, g_mask, g_router, g_dns;
static uint32_t          g_xid;

/* ------------------------------------------------------------------ */

static void options_parse(const uint8_t *opt, uint32_t len)
{
    uint32_t i = 0;

    while (i + 1 < len) {
        uint8_t code = opt[i];
        uint8_t n;

        if (code == 0) { i++; continue; }       /* pad */
        if (code == OPT_END) return;

        n = opt[i + 1];
        if (i + 2 + n > len) return;

        switch (code) {
        case OPT_MSG_TYPE:
            if (n >= 1) g_got_type = opt[i + 2];
            break;
        case OPT_SUBNET:
            if (n >= 4) g_mask = IPV4(opt[i+2], opt[i+3], opt[i+4], opt[i+5]);
            break;
        case OPT_ROUTER:
            if (n >= 4) g_router = IPV4(opt[i+2], opt[i+3], opt[i+4], opt[i+5]);
            break;
        case OPT_DNS:
            if (n >= 4) g_dns = IPV4(opt[i+2], opt[i+3], opt[i+4], opt[i+5]);
            break;
        case OPT_SERVER_ID:
            if (n >= 4) g_server = IPV4(opt[i+2], opt[i+3], opt[i+4], opt[i+5]);
            break;
        default:
            break;
        }

        i += 2 + n;
    }
}

static void dhcp_rx(uint32_t src_ip, uint16_t src_port,
                    const uint8_t *data, uint32_t len)
{
    const struct dhcp_pkt *p = (const struct dhcp_pkt *)data;

    (void)src_ip;
    (void)src_port;

    /* The fixed part plus the magic; the options may be shorter than
       the structure says, because nothing pads them out. */
    if (len < 240) return;
    if (p->op != BOOTREPLY) return;
    if (ntoh32(p->magic) != DHCP_MAGIC) return;

    /*
     * The transaction id is the only thing tying a reply to our
     * request. Without checking it, another machine's lease is
     * indistinguishable from ours - and on a busy network that is not
     * a hypothetical.
     */
    if (ntoh32(p->xid) != g_xid) return;

    g_offered = ntoh32(p->yiaddr);
    options_parse(p->options, len - 240);
}

/* ------------------------------------------------------------------ */

static uint32_t put_option(uint8_t *o, uint32_t at, uint8_t code,
                           const uint8_t *data, uint8_t len)
{
    o[at++] = code;
    o[at++] = len;
    while (len--) o[at++] = *data++;
    return at;
}

static void send_message(uint8_t type, uint32_t requested, uint32_t server)
{
    static struct dhcp_pkt p;       /* 576 bytes: too big for a stack */
    const struct net_dev *dev = net_device();
    uint8_t want[] = { OPT_SUBNET, OPT_ROUTER, OPT_DNS };
    uint32_t at = 0;
    uint32_t i;

    for (i = 0; i < sizeof(p); i++) ((uint8_t *)&p)[i] = 0;

    p.op    = BOOTREQUEST;
    p.htype = 1;                    /* Ethernet */
    p.hlen  = ETH_ALEN;
    p.xid   = hton32(g_xid);
    /*
     * Ask for the reply to be broadcast. A server that unicasts it has
     * to ARP for an address we do not have yet, and some will simply
     * not manage it.
     */
    p.flags = hton16(0x8000);
    p.magic = hton32(DHCP_MAGIC);
    for (i = 0; i < ETH_ALEN; i++) p.chaddr[i] = dev->mac[i];

    at = put_option(p.options, at, OPT_MSG_TYPE, &type, 1);

    /* The client identifier - hardware type 1 and the MAC - which every
       client of the era's successors sends and some home routers key a
       lease on. RFC 2132, option 61. */
    {
        uint8_t id[1 + ETH_ALEN];

        id[0] = 1;
        for (i = 0; i < ETH_ALEN; i++) id[1 + i] = dev->mac[i];
        at = put_option(p.options, at, 61, id, sizeof id);
    }

    if (requested) {
        uint8_t v[4] = { (uint8_t)(requested >> 24), (uint8_t)(requested >> 16),
                         (uint8_t)(requested >> 8), (uint8_t)requested };
        at = put_option(p.options, at, OPT_REQUESTED_IP, v, 4);
    }
    if (server) {
        uint8_t v[4] = { (uint8_t)(server >> 24), (uint8_t)(server >> 16),
                         (uint8_t)(server >> 8), (uint8_t)server };
        at = put_option(p.options, at, OPT_SERVER_ID, v, 4);
    }

    at = put_option(p.options, at, OPT_PARAM_LIST, want, sizeof(want));
    p.options[at++] = OPT_END;

    /*
     * **PADDED TO BOOTP's 300 BYTES**, which RFC 1542 asks a client to
     * send and which some servers and relays enforce. This sent 249,
     * which QEMU's server accepts; a router that drops it says nothing,
     * and the ProBook's said nothing to sixty of them.
     */
    while (240 + at < 300) p.options[at++] = 0;

    udp_send(0xFFFFFFFFu, DHCP_SERVER_PORT, DHCP_CLIENT_PORT,
             &p, 240 + at);
}

static int wait_for(int type, uint32_t timeout_ms)
{
    DWORD deadline = timer_ms() + timeout_ms;

    while ((int32_t)(timer_ms() - deadline) < 0) {
        if (g_got_type == type) return 0;
        thread_sleep(1);
    }
    return -1;
}

/*
 * **A MESSAGE IS SENT AGAIN EVERY TWO SECONDS UNTIL IT IS ANSWERED**,
 * which RFC 2131 asks of a client and which this did not do until the
 * first Wi-Fi join: one DISCOVER, sent the moment the four-way handshake
 * finished, and eight seconds of waiting for a reply to a frame the
 * radio may well have lost. On the emulator's wire the first one always
 * arrives, which is why one was enough for a year.
 */
static int ask(int type, uint32_t offered, uint32_t server, int want,
               uint32_t timeout_ms)
{
    DWORD deadline = timer_ms() + timeout_ms;

    do {
        DWORD left = deadline - timer_ms();

        g_got_type = 0;
        send_message(type, offered, server);
        if (wait_for(want, left < 2000 ? left : 2000) == 0) return 0;
    } while ((int32_t)(timer_ms() - deadline) < 0);
    return -1;
}

int dhcp_configure(uint32_t timeout_ms)
{
    if (!net_up()) return -1;

    /*
     * Any number will do as long as it is ours and does not repeat
     * within a lease. The clock is what this machine has.
     */
    g_xid = 0x57494E00u ^ timer_ms();

    g_got_type = 0;
    g_offered = g_server = g_mask = g_router = g_dns = 0;

    if (udp_bind(DHCP_CLIENT_PORT, dhcp_rx) != 0) return -1;

    if (ask(DHCP_DISCOVER, 0, 0, DHCP_OFFER, timeout_ms) != 0) {
        udp_unbind(DHCP_CLIENT_PORT);
        kprintf("dhcp: no offer\n");
        return -1;
    }

    {
        uint32_t offered = g_offered, server = g_server;

        if (ask(DHCP_REQUEST, offered, server, DHCP_ACK, timeout_ms) != 0) {
            udp_unbind(DHCP_CLIENT_PORT);
            kprintf("dhcp: offered %u.%u.%u.%u but never acknowledged\n",
                    (offered >> 24) & 0xFF, (offered >> 16) & 0xFF,
                    (offered >> 8) & 0xFF, offered & 0xFF);
            return -1;
        }

        udp_unbind(DHCP_CLIENT_PORT);

        /* A server that offered no netmask is telling us it expects the
           classful default, and for anything a machine is likely to be
           given that is a /24. */
        net_configure(g_offered, g_mask ? g_mask : IPV4(255, 255, 255, 0),
                      g_router, g_dns);
    }

    return 0;
}
