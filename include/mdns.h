#ifndef MDNS_H
#define MDNS_H

#include "types.h"

/*
 * Finding the printers on the network, milestone 19.4: DNS-SD over
 * multicast DNS (RFC 6763 and 6762), asked for `_ipp._tcp.local`, which
 * is how an IPP Everywhere printer announces itself.
 *
 * The question is a LEGACY UNICAST one (RFC 6762 6.7): sent to
 * 224.0.0.251:5353 from an ordinary port, so a responder answers to that
 * port directly - and the card needs no multicast filter, nothing here
 * listens on 5353, and only the multicast MAC on the way out is new.
 */

struct mdns_printer {
    char name[64];          /* the instance, "Brother DCP-L2530DW series" */
    char model[64];         /* TXT ty=, or empty */
    char uri[96];           /* ipp://192.0.2.20:631/ipp/print */
    char host_uri[128];     /* ipp://BRW0123456789AB.local/ipp/print */
};

/* The printers that answer within `wait_ms`, at most `max`: how many. */
int mdns_browse(struct mdns_printer *out, int max, uint32_t wait_ms);

/* The hosts offering another service - "_smb._tcp.local", a file server,
   milestone 42: each instance's name, its host and the host's address. */
struct mdns_host {
    char     name[64];
    char     host[96];
    uint32_t ip;
};
int mdns_browse_hosts(const char *service, struct mdns_host *out, int max,
                      uint32_t wait_ms);

/*
 * **A PRINTER IS KEPT BY ITS NAME, NOT ITS ADDRESS**: a router hands a
 * printer a new address when it likes, and the name its SRV record gives
 * - "BRW0123456789AB.local" - stays. So an installed printer's URI names
 * the host, and this asks for its A record when a document goes: 0 and
 * the address, or -1 when nothing answered within `wait_ms`. An answer is
 * kept for a minute, which is two questions a job rather than one.
 */
int mdns_resolve(const char *host, uint32_t *ip, uint32_t wait_ms);

/* Whether `host` is a name mDNS answers for: it ends in ".local". */
int mdns_is_local(const char *host);

/*
 * The answers, read. No network in it: one state collects the records of
 * several responses - a responder's PTR, SRV, TXT and A may come in
 * different ones - and mdns_result joins them into printers.
 */
#define MDNS_MAX 8

struct mdns_state {
    int nptr, nsrv, ntxt, na;
    struct { char inst[96]; } ptr[MDNS_MAX];
    struct { char inst[96]; char target[96]; uint16_t port; } srv[MDNS_MAX];
    struct { char inst[96]; char rp[40]; char ty[64]; } txt[MDNS_MAX];
    struct { char host[96]; uint32_t ip; } a[MDNS_MAX];
};

void mdns_reset(struct mdns_state *s);
int  mdns_parse(struct mdns_state *s, const uint8_t *msg, uint32_t len);
int  mdns_result(const struct mdns_state *s, struct mdns_printer *out,
                 int max);

/* The parser, against a fabricated answer. */
void mdns_selftest(void);

#endif
