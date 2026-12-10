/*
 * tcp.c - TCP, which is the half of the network stack that remembers.
 *
 * Everything below this file is stateless: a frame arrives, something
 * looks at it, and either a reply goes out or it does not. UDP is a
 * checksum and a port number. TCP is a state machine per connection,
 * two sequence number spaces, a retransmission timer and a window, and
 * it is most of milestone 12.11 by itself.
 *
 * Both halves of the open are here now. The active one - a client -
 * came with 12.11; the passive one arrived with 12.17, because a BSD socket
 * layer without listen and accept is not one, and because a listening
 * socket is what makes the whole thing self-testable over loopback
 * rather than needing somebody else's machine to connect to.
 *
 * Three rules hold this together, and each of them is a bug that did
 * not happen:
 *
 * - SEQUENCE NUMBERS WRAP. They live on a modular 32-bit space, so
 *   `a < b` is a lie and `(int32_t)(a - b) < 0` is the truth. Every
 *   comparison here goes through seq_lt and its neighbours, and none is
 *   written out by hand - because the one written out by hand is the
 *   one that fails after four gigabytes.
 *
 * - THE STATE IS TOUCHED FROM TWO CONTEXTS. Segments arrive in the
 *   interrupt; connect, send, recv and close run in a thread. So every
 *   access to a control block sits inside irq_save, the reads in the
 *   waiting loops included - which is what makes the compiler reload
 *   them as well as what makes them atomic.
 *
 * - NOTHING IN THE INTERRUPT WAITS. A segment needing the peer's MAC
 *   finds it in the ARP cache or is not sent, because the connection
 *   resolved it once at connect time and kept it.
 *
 * What is deliberately absent, so that it is decided rather than
 * discovered later:
 *
 * - CONGESTION CONTROL IS SLOW START AND NOTHING ELSE. The send buffer
 *   was four kilobytes until 19.4 and that was the congestion window;
 *   a print job is a bulk upload, so the buffer is 32K and `cwnd` stands
 *   in front of it - RFC 5681's slow start and congestion avoidance,
 *   RFC 3390's initial window, and a timeout cutting it to one segment.
 *   No fast retransmit and no fast recovery: a loss waits for the timer.
 * - NO OUT-OF-ORDER QUEUE and no SACK. A segment that is not the next
 *   one is dropped and re-acknowledged, so one lost segment costs a
 *   retransmission of everything after it. Correct, and slow on a lossy
 *   path.
 * - NO DELAYED ACK and no Nagle. Both trade latency for packets and
 *   neither is worth having before there is something to measure.
 */

#include "net.h"
#include "poll.h"
#include "timer.h"
#include "thread.h"
#include "io.h"
#include "serial.h"

#define TCP_CONNS         8     /* a listener, its children, and a
                                   client all want one at once */
#define TCP_BACKLOG       4
#define TCP_SND_BUF   32768
#define TCP_RCV_BUF   32768     /* half of it has to be worth offering:
                                   see rcv_window, where half of eight
                                   kilobytes turned out not to be */
#define TCP_MSS        1460

#define TCP_TICK_MS      50

/*
 * HOW LONG A CONNECTION THE CALLER HAS CLOSED MAY TAKE TO FINISH. Our
 * FIN acknowledged, theirs lost - a Wi-Fi link drops it, and a peer that
 * gave up sends nothing more - leaves FIN_WAIT_2 with no timer running,
 * and the reaper frees only CLOSED and TIME_WAIT. Eight of those and
 * every connection on the machine failed until a restart: an EliteBook
 * whose updater could not reach GitHub for the rest of a long session,
 * December 2026. Linux gives an orphan sixty seconds (tcp_fin_timeout);
 * so does this, and it covers every closing state rather than one.
 */
#define TCP_ORPHAN_MS 60000
#define TCP_RTO_MIN    1000     /* RFC 6298 says a second, and means it */
#define TCP_RTO_MAX   16000
#define TCP_RETRIES       6
#define TCP_MSL_MS    10000     /* see the note on TIME_WAIT in tcp_close */

#define F_FIN  0x01
#define F_SYN  0x02
#define F_RST  0x04
#define F_PSH  0x08
#define F_ACK  0x10

enum tcp_state {
    ST_FREE = 0,
    ST_LISTEN,              /* waiting for somebody to start */
    ST_SYN_SENT,
    ST_SYN_RCVD,            /* they started; our SYN is unacknowledged */
    ST_ESTABLISHED,
    ST_CLOSE_WAIT,          /* they closed; we may still send */
    ST_FIN_WAIT_1,          /* we closed; our FIN is unacknowledged */
    ST_FIN_WAIT_2,          /* our FIN is acknowledged; theirs is not here */
    ST_CLOSING,             /* both ends closed at once */
    ST_LAST_ACK,
    ST_TIME_WAIT,
    ST_CLOSED
};

struct tcp_hdr {
    uint16_t src_port;
    uint16_t dst_port;
    uint32_t seq;
    uint32_t ack;
    uint8_t  off;           /* header length in 32-bit words, high nibble */
    uint8_t  flags;
    uint16_t window;
    uint16_t checksum;
    uint16_t urgent;
} __attribute__((packed));

struct tcb {
    enum tcp_state state;
    int      handle;        /* what the caller holds; never reused */
    int      released;      /* the caller has let go, and the slot may be
                               reaped once the protocol has finished */
    DWORD    orphan_at;     /* released and still not finished by then:
                               given up, see TCP_ORPHAN_MS */
    int      error;

    /*
     * A listening block holds no connection. It has a port, a queue of
     * connections that completed their handshake, and nothing else -
     * every field below about sequence numbers is meaningless in it.
     */
    int      is_listener;
    int      backlog[TCP_BACKLOG];
    int      nbacklog;
    int      listener;                  /* which one a SYN_RCVD belongs to */

    uint32_t peer_ip;
    uint16_t peer_port;
    uint16_t local_port;
    uint8_t  next_hop[ETH_ALEN];
    uint32_t mss;

    /*
     * The send side. snd[0] always carries sequence number snd_una, so
     * acknowledged bytes are shifted off the front rather than tracked
     * with a second index - the shift is cheaper than the arithmetic
     * mistakes.
     */
    uint32_t snd_una;
    uint32_t snd_nxt;
    /*
     * The highest number ever sent. A timeout rewinds snd_nxt to resend
     * from the hole, and the receiver may then acknowledge data it had
     * all along - which an acceptance test against snd_nxt threw away,
     * so every recovery round's acknowledgements were ignored until the
     * connection gave up. Found in 19.5 by `netdrop`.
     */
    uint32_t snd_max;
    uint32_t snd_wnd;
    /*
     * Fast retransmit and NewReno, RFC 5681 3.2 and RFC 6582: three
     * duplicate acknowledgements are a lost segment, resent at once
     * rather than after a second's timeout, and a partial acknowledgement
     * in recovery names the next hole.
     */
    int      dupacks;
    int      in_recovery;
    uint32_t recover;       /* snd_max when recovery began */
    uint32_t cwnd;          /* nought until the first push sets it */
    uint32_t ssthresh;
    uint8_t  snd[TCP_SND_BUF];
    uint32_t snd_len;
    int      fin_queued;    /* a FIN sits immediately after snd_len */
    int      fin_sent;
    int      fin_acked;

    uint32_t rcv_nxt;
    uint32_t rcv_adv;       /* the right edge, which never moves back */
    uint8_t  rcv[TCP_RCV_BUF];
    uint32_t rcv_len;
    uint32_t adv_wnd;       /* what we last told them we could take */
    int      peer_fin;

    /* Retransmission, and the round-trip estimate that sizes it. */
    DWORD    rto_at;        /* zero means disarmed */
    uint32_t rto;
    int      retries;
    DWORD    rtt_started;
    uint32_t rtt_seq;       /* the sample is good once this is acked */
    int      rtt_pending;
    int      srtt, rttvar;

    DWORD    reap_at;
};

static struct tcb g_tcb[TCP_CONNS];
static int        g_next_handle = 1;
static uint16_t   g_next_port   = 49152;
static int        g_ticking;

/* ------------------------------------------------------------------ */

/*
 * The sequence space is modular, so every comparison is a subtraction
 * read as signed. Writing `a < b` anywhere in this file is a bug that
 * takes four gigabytes of traffic to show itself.
 */
static int seq_le(uint32_t a, uint32_t b) { return (int32_t)(a - b) <= 0; }
static int seq_gt(uint32_t a, uint32_t b) { return (int32_t)(a - b) >  0; }

static void copy_bytes(uint8_t *dst, const uint8_t *src, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++) dst[i] = src[i];
}

static struct tcb *tcb_find(uint32_t peer_ip, uint16_t peer_port,
                            uint16_t local_port)
{
    int i;

    for (i = 0; i < TCP_CONNS; i++)
        if (g_tcb[i].state != ST_FREE && !g_tcb[i].is_listener &&
            g_tcb[i].peer_ip    == peer_ip &&
            g_tcb[i].peer_port  == peer_port &&
            g_tcb[i].local_port == local_port)
            return &g_tcb[i];

    return NULL;
}

/*
 * A listener is found by port alone, and only after the four-tuple has
 * failed - because an established connection and the listener that
 * created it share a local port, and a segment belonging to the
 * connection must never be handed to the listener.
 */
static struct tcb *tcb_listener(uint16_t local_port)
{
    int i;

    for (i = 0; i < TCP_CONNS; i++)
        if (g_tcb[i].state == ST_LISTEN && g_tcb[i].is_listener &&
            g_tcb[i].local_port == local_port)
            return &g_tcb[i];

    return NULL;
}

/* Called with interrupts already off. */
static struct tcb *tcb_by_handle(int handle)
{
    int i;

    if (handle <= 0) return NULL;

    for (i = 0; i < TCP_CONNS; i++)
        if (g_tcb[i].state != ST_FREE && g_tcb[i].handle == handle &&
            !g_tcb[i].released)
            return &g_tcb[i];

    return NULL;
}

static void tcb_clear(struct tcb *t)
{
    t->state       = ST_FREE;
    t->released    = 0;
    t->error       = 0;
    t->snd_len     = 0;
    t->cwnd        = 0;
    t->ssthresh    = 0xFFFFFFFFu;
    t->dupacks     = 0;
    t->in_recovery = 0;
    t->rcv_len     = 0;
    t->fin_queued  = 0;
    t->fin_sent    = 0;
    t->fin_acked   = 0;
    t->peer_fin    = 0;
    t->rto_at      = 0;
    t->reap_at     = 0;
    t->is_listener = 0;
    t->nbacklog    = 0;
    t->listener    = 0;
    t->retries     = 0;
    t->rtt_pending = 0;
    t->srtt        = 0;
    t->rttvar      = 0;
    t->adv_wnd     = 0;
    t->rcv_adv     = 0;
}

/* ------------------------------------------------------------------ */

/*
 * What to advertise, and the single most expensive thing in this file
 * to get wrong - because getting it wrong does not fail, it crawls.
 *
 * Two rules, and the first one is not "how much is free":
 *
 * A WINDOW TOO SMALL TO BE USED IS WORSE THAN NO WINDOW. A sender will
 * not put a partial segment into a window smaller than its own maximum
 * segment size - that is the sender's half of silly window avoidance,
 * and it is correct. So an advertisement of a few hundred bytes does
 * not get a few hundred bytes sent: it gets NOTHING sent until the
 * peer's persist timer fires, seconds later, and this stack advertised
 * exactly that on every buffer refill. Offer nothing until half the
 * buffer is free, and then offer all of it.
 *
 * THE RIGHT EDGE IS A PROMISE. rcv_nxt plus the window is the highest
 * sequence number we have said we will take, and the peer may already
 * have sent into it. So the edge may move forward and must never move
 * back: as the buffer fills the advertisement shrinks towards zero on
 * its own, which is the honest way to close a window.
 */
static uint32_t rcv_window(struct tcb *t)
{
    uint32_t space = TCP_RCV_BUF - t->rcv_len;
    uint32_t promised;

    if (space >= TCP_RCV_BUF / 2) return space;

    promised = seq_gt(t->rcv_adv, t->rcv_nxt) ? t->rcv_adv - t->rcv_nxt : 0;
    return promised < space ? promised : space;
}

/*
 * One segment out. The acknowledgement field always carries rcv_nxt and
 * the window always carries what may be taken, whatever the caller is
 * sending: there is never a reason to send a stale one, and a window
 * that lags is how a connection deadlocks with both ends waiting.
 */
static void tcp_out(struct tcb *t, uint8_t flags, uint32_t seq,
                    const uint8_t *data, uint32_t len, int with_mss)
{
    struct tcp_hdr *h;
    uint32_t hlen = (uint32_t)sizeof(*h) + (with_mss ? 4u : 0u);
    uint32_t tlen = hlen + len;
    uint32_t wnd  = rcv_window(t);
    uint8_t *p;

    h = (struct tcp_hdr *)net_ip_start(t->next_hop, t->peer_ip,
                                       IP_PROTO_TCP, tlen);
    if (!h) return;

    h->src_port = hton16(t->local_port);
    h->dst_port = hton16(t->peer_port);
    h->seq      = hton32(seq);
    h->ack      = hton32(t->rcv_nxt);
    h->off      = (uint8_t)((hlen / 4) << 4);
    h->flags    = flags;
    h->window   = hton16((uint16_t)wnd);
    h->checksum = 0;
    h->urgent   = 0;

    p = (uint8_t *)h + sizeof(*h);
    if (with_mss) {
        p[0] = 2;                       /* kind: maximum segment size */
        p[1] = 4;                       /* length, this byte pair included */
        p[2] = (uint8_t)(TCP_MSS >> 8);
        p[3] = (uint8_t)TCP_MSS;
        p += 4;
    }
    copy_bytes(p, data, len);

    h->checksum = hton16(net_l4_checksum(IP_PROTO_TCP,
                                         net_source(t->peer_ip), t->peer_ip,
                                         h, tlen));
    t->adv_wnd = wnd;
    t->rcv_adv = t->rcv_nxt + wnd;
    net_ip_send(tlen);
}

/*
 * A reset for a segment belonging to no connection - a late one after a
 * close, usually. It has no control block, so it is built by hand, and
 * it goes out only if the peer's MAC is already known: this runs in the
 * interrupt, and ARP is not available there.
 */
static void tcp_reset(uint32_t peer_ip, uint16_t peer_port,
                      uint16_t local_port, uint32_t seq, uint32_t ack,
                      uint8_t in_flags, uint32_t dlen)
{
    uint8_t mac[ETH_ALEN];
    struct tcp_hdr *h;
    uint32_t rseq, rack;
    uint8_t  rflags;

    if (net_route(peer_ip, mac, 0) != 0) return;

    /*
     * A segment carrying an acknowledgement tells us which sequence
     * number it believes we are at, so the reset uses that and needs no
     * acknowledgement of its own. One that does not forces us to
     * acknowledge everything it occupied - its SYN and its FIN
     * included, because each of those takes a sequence number.
     */
    if (in_flags & F_ACK) {
        rseq   = ack;
        rack   = 0;
        rflags = F_RST;
    } else {
        rseq   = 0;
        rack   = seq + dlen + ((in_flags & F_SYN) ? 1u : 0u)
                            + ((in_flags & F_FIN) ? 1u : 0u);
        rflags = F_RST | F_ACK;
    }

    h = (struct tcp_hdr *)net_ip_start(mac, peer_ip, IP_PROTO_TCP,
                                       sizeof(*h));
    if (!h) return;

    h->src_port = hton16(local_port);
    h->dst_port = hton16(peer_port);
    h->seq      = hton32(rseq);
    h->ack      = hton32(rack);
    h->off      = 5 << 4;
    h->flags    = rflags;
    h->window   = 0;
    h->checksum = 0;
    h->urgent   = 0;
    h->checksum = hton16(net_l4_checksum(IP_PROTO_TCP,
                                         net_source(peer_ip), peer_ip,
                                         h, sizeof(*h)));
    net_ip_send(sizeof(*h));
}

/* ------------------------------------------------------------------ */

/* Retransmission timeouts taken as loss, and segments resent for three
   duplicate acknowledgements, since boot: a job that needed them says
   how many. */
static volatile uint32_t g_timeouts, g_fast, g_orphans;

uint32_t tcp_timeouts(void) { return g_timeouts; }
uint32_t tcp_fast_retransmits(void) { return g_fast; }

static void rto_update(struct tcb *t)
{
    /*
     * Armed whenever something is outstanding - and also when the peer
     * has shut its window while we still hold data, because then
     * nothing is in flight to time out and the timer is the only thing
     * that will ever probe it again. A connection that disarms there
     * waits for a window update the peer believes it already sent.
     */
    int outstanding = (t->snd_una != t->snd_nxt) ||
                      (t->snd_len > 0 && t->snd_wnd == 0);

    if (!outstanding) {
        t->rto_at  = 0;
        t->retries = 0;
    } else if (!t->rto_at) {
        t->rto_at = timer_ms() + t->rto;
    }
}

/* RFC 6298's estimator, in milliseconds and integers. */
static void rtt_sample(struct tcb *t, uint32_t r)
{
    if (!t->srtt) {
        t->srtt   = (int)r;
        t->rttvar = (int)r / 2;
    } else {
        int d = t->srtt - (int)r;

        if (d < 0) d = -d;
        t->rttvar = (3 * t->rttvar + d) / 4;
        t->srtt   = (7 * t->srtt + (int)r) / 8;
    }

    t->rto = (uint32_t)(t->srtt + 4 * t->rttvar);
    if (t->rto < TCP_RTO_MIN) t->rto = TCP_RTO_MIN;
    if (t->rto > TCP_RTO_MAX) t->rto = TCP_RTO_MAX;
}

/*
 * Send whatever may now go out: new data, up to the smaller of what the
 * peer will take and what fits in a segment, then the FIN if everything
 * before it has gone. Returns whether anything was sent, because a
 * segment carries the acknowledgement with it and a bare ACK afterwards
 * would be a wasted frame.
 */
/* The first unacknowledged segment, again, now. */
static void resend_head(struct tcb *t)
{
    uint32_t n = t->snd_len < t->mss ? t->snd_len : t->mss;

    if (!n) return;
    tcp_out(t, F_ACK | F_PSH, t->snd_una, t->snd, n, 0);
    t->rtt_pending = 0;                 /* Karn */
    t->rto_at = timer_ms() + t->rto;
    g_fast++;
}

static int tcp_push(struct tcb *t)
{
    int sent = 0;

    if (t->state != ST_ESTABLISHED && t->state != ST_CLOSE_WAIT &&
        t->state != ST_FIN_WAIT_1  && t->state != ST_LAST_ACK &&
        t->state != ST_CLOSING)
        return 0;

    /* RFC 3390: min(4 * MSS, max(2 * MSS, 4380)), set once the MSS is
       known, which by the first push it is. */
    if (!t->cwnd) {
        t->cwnd = 2 * t->mss > 4380 ? 2 * t->mss : 4380;
        if (t->cwnd > 4 * t->mss) t->cwnd = 4 * t->mss;
    }

    for (;;) {
        uint32_t inflight = t->snd_nxt - t->snd_una;
        uint32_t wnd = t->snd_wnd < t->cwnd ? t->snd_wnd : t->cwnd;
        uint32_t usable, n;

        if (inflight >= t->snd_len) break;
        if (wnd <= inflight) break;

        usable = wnd - inflight;
        n = t->snd_len - inflight;
        if (n > usable) n = usable;
        if (n > t->mss) n = t->mss;

        tcp_out(t, F_ACK | F_PSH, t->snd_nxt, t->snd + inflight, n, 0);

        if (!t->rtt_pending) {
            t->rtt_pending = 1;
            t->rtt_started = timer_ms();
            t->rtt_seq     = t->snd_nxt + n - 1;
        }

        t->snd_nxt += n;
        if (seq_gt(t->snd_nxt, t->snd_max)) t->snd_max = t->snd_nxt;
        sent = 1;
    }

    if (t->fin_queued && !t->fin_sent &&
        t->snd_nxt == t->snd_una + t->snd_len) {
        tcp_out(t, F_ACK | F_FIN, t->snd_nxt, NULL, 0, 0);
        t->snd_nxt++;
        if (seq_gt(t->snd_nxt, t->snd_max)) t->snd_max = t->snd_nxt;
        t->fin_sent = 1;
        sent = 1;
    }

    rto_update(t);
    return sent;
}

/* ------------------------------------------------------------------ */

/*
 * The option list on a SYN. Only the maximum segment size is read; the
 * rest - window scale, timestamps, SACK permitted - are neither offered
 * nor honoured, which is legal and costs throughput on a fat pipe
 * rather than correctness.
 *
 * The length byte is the trap. A zero or a one there would leave the
 * walk exactly where it started, so a broken peer could hang the
 * interrupt handler with four bytes.
 */
static void parse_options(struct tcb *t, const uint8_t *opt, uint32_t len)
{
    uint32_t i = 0;

    while (i < len) {
        uint8_t kind = opt[i];
        uint8_t l;

        if (kind == 0) break;               /* end of option list */
        if (kind == 1) { i++; continue; }   /* no-operation padding */
        if (i + 1 >= len) break;

        l = opt[i + 1];
        if (l < 2 || i + l > len) break;

        if (kind == 2 && l == 4) {
            uint32_t m = ((uint32_t)opt[i + 2] << 8) | opt[i + 3];

            /*
             * This REPLACES the assumed 536 rather than only lowering
             * it. Writing it as "take it if it is smaller" looks
             * conservative and is a bug: 536 is what to assume when
             * nobody has said, not a ceiling, and a peer announcing
             * 1460 would have been ignored forever.
             */
            if (m >= 536) t->mss = m > TCP_MSS ? TCP_MSS : m;
        }

        i += l;
    }
}

static void enter_time_wait(struct tcb *t)
{
    t->state   = ST_TIME_WAIT;
    t->rto_at  = 0;
    t->reap_at = timer_ms() + 2 * TCP_MSL_MS;
}

static void conn_done(struct tcb *t, int err)
{
    t->state   = ST_CLOSED;
    t->error   = err;
    t->rto_at  = 0;
    t->reap_at = timer_ms();
}

/*
 * One segment. Wrapped rather than edited, because this function
 * returns from a dozen places - a short header, a bad checksum, a
 * closed port - and a wake that has to be repeated at each of them is
 * a wake that will eventually be forgotten at one of them.
 */
static void tcp_rx_one(uint32_t src_ip, uint32_t dst_ip, const uint8_t *seg,
                       uint32_t len)
{
    const struct tcp_hdr *h = (const struct tcp_hdr *)seg;
    struct tcb *t;
    const uint8_t *data;
    uint32_t off, dlen, seq, ack;
    uint16_t sport, dport;
    uint8_t  flags;
    int ack_now = 0;
    int whole = 1;          /* was all of this segment's data taken? */

    if (len < sizeof(*h)) return;
    if (net_l4_checksum(IP_PROTO_TCP, src_ip, dst_ip, seg, len) != 0) return;

    off = (uint32_t)(h->off >> 4) * 4;
    if (off < sizeof(*h) || off > len) return;

    data  = seg + off;
    dlen  = len - off;
    seq   = ntoh32(h->seq);
    ack   = ntoh32(h->ack);
    sport = ntoh16(h->src_port);
    dport = ntoh16(h->dst_port);
    flags = h->flags;

    t = tcb_find(src_ip, sport, dport);

    /*
     * Nothing matched the four-tuple. A bare SYN to a port somebody is
     * listening on is a new connection; anything else is a segment for
     * a connection that does not exist.
     */
    if (!t && (flags & F_SYN) && !(flags & F_ACK)) {
        struct tcb *l = tcb_listener(dport);

        if (l && l->nbacklog < TCP_BACKLOG) {
            int i;

            for (i = 0; i < TCP_CONNS; i++)
                if (g_tcb[i].state == ST_FREE) { t = &g_tcb[i]; break; }

            if (t) {
                tcb_clear(t);
                t->handle     = g_next_handle++;
                t->peer_ip    = src_ip;
                t->peer_port  = sport;
                t->local_port = dport;
                t->listener   = l->handle;
                t->mss        = 536;
                t->snd_wnd    = TCP_MSS;
                t->rto        = TCP_RTO_MIN;

                /* Where the reply goes. In interrupt context, so the
                   answer is whatever ARP already knows - which for a
                   peer that just sent us a packet it does. */
                net_route(src_ip, t->next_hop, 0);

                t->rcv_nxt = seq + 1;
                t->rcv_adv = t->rcv_nxt;
                t->snd_una = t->snd_nxt =
                    (uint32_t)timer_ms() * 250009u + 0x1F0B00CEu;
                t->state = ST_SYN_RCVD;

                if (off > sizeof(*h))
                    parse_options(t, seg + sizeof(*h),
                                  off - (uint32_t)sizeof(*h));

                tcp_out(t, F_SYN | F_ACK, t->snd_nxt, NULL, 0, 1);
                t->snd_nxt++;               /* the SYN takes a number */
                t->snd_max = t->snd_nxt;
                t->rto_at = timer_ms() + t->rto;
                return;
            }
        }

        /* No listener, or no room. A reset is what tells the other end
           now rather than after its retries run out. */
        tcp_reset(src_ip, sport, dport, seq, ack, flags, dlen);
        return;
    }

    if (!t) {
        /* A reset needs no reset in return, or two machines trade them
           until one of them stops. */
        if (!(flags & F_RST))
            tcp_reset(src_ip, sport, dport, seq, ack, flags, dlen);
        return;
    }

    if (flags & F_RST) {
        /*
         * A reset ends it now and there is nothing to send back. It is
         * a failure for a connection still being set up or still in
         * use, and an ordinary end for one already closing - a peer
         * that resets instead of completing a close is common and is
         * not a fault of ours.
         */
        conn_done(t, (t->state == ST_SYN_SENT ||
                      t->state == ST_ESTABLISHED ||
                      t->state == ST_CLOSE_WAIT) ? -1 : 0);
        return;
    }

    if (t->state == ST_SYN_SENT) {
        if (!(flags & F_SYN) || !(flags & F_ACK)) return;
        if (ack != t->snd_nxt) return;          /* not for this open */

        t->snd_una = ack;
        t->snd_wnd = ntoh16(h->window);
        t->rcv_nxt = seq + 1;
        t->rcv_adv = t->rcv_nxt;    /* the SYN's window was advertised
                                       against a sequence space that did
                                       not exist yet */
        t->state   = ST_ESTABLISHED;

        if (off > sizeof(*h))
            parse_options(t, seg + sizeof(*h), off - (uint32_t)sizeof(*h));

        if (t->rtt_pending) {
            rtt_sample(t, (uint32_t)(timer_ms() - t->rtt_started));
            t->rtt_pending = 0;
        }

        rto_update(t);
        tcp_out(t, F_ACK, t->snd_nxt, NULL, 0, 0);
        return;
    }

    if (t->state == ST_TIME_WAIT) {
        /*
         * Their FIN again, because our acknowledgement of it was lost.
         * Sending it again and restarting the clock is the entire
         * purpose of sitting here rather than freeing the block: the
         * other end cannot finish until one of these arrives.
         */
        if (flags & F_FIN) {
            tcp_out(t, F_ACK, t->snd_nxt, NULL, 0, 0);
            t->reap_at = timer_ms() + 2 * TCP_MSL_MS;
        }
        return;
    }

    if (t->state == ST_CLOSED) return;

    /*
     * The third segment of a passive open. Everything is already in
     * place; what this proves is that the other end received OUR
     * sequence number, which is the entire purpose of the third leg -
     * and it is why a handshake is three messages rather than two.
     */
    if (t->state == ST_SYN_RCVD) {
        struct tcb *l;

        if (!(flags & F_ACK) || ack != t->snd_nxt) return;

        t->snd_una = ack;
        t->snd_wnd = ntoh16(h->window);
        t->state = ST_ESTABLISHED;
        rto_update(t);

        l = tcb_listener(t->local_port);
        if (l && l->handle == t->listener && l->nbacklog < TCP_BACKLOG) {
            l->backlog[l->nbacklog++] = t->handle;
        } else {
            /* The listener went away between the SYN and this. */
            conn_done(t, -1);
            return;
        }

        /* Data may ride on the same segment as the acknowledgement, so
           this falls through rather than returning. */
    }

    /*
     * A SYN at this point is their half of the handshake being
     * retransmitted, because the acknowledgement we sent for it was
     * lost. It carries no new sequence space and would otherwise fall
     * through everything below without producing a reply - so they
     * would keep asking and then give up on a connection that is, from
     * here, working perfectly.
     */
    if (flags & F_SYN) ack_now = 1;

    /* ---- what they have acknowledged ---- */

    if (flags & F_ACK) {
        if (seq_gt(ack, t->snd_una) && seq_le(ack, t->snd_max)) {
            uint32_t acked = ack - t->snd_una;
            uint32_t d = acked;

            /*
             * A FIN we sent occupies one sequence number after the last
             * byte, so an acknowledgement one past the buffer is that
             * FIN rather than data which is not there. That difference
             * is the whole of the bookkeeping.
             */
            if (d > t->snd_len) d = t->snd_len;

            copy_bytes(t->snd, t->snd + d, t->snd_len - d);
            t->snd_len -= d;
            t->snd_una  = ack;
            /* Past a rewound snd_nxt: what was already there is not
               sent again. */
            if (seq_gt(ack, t->snd_nxt)) t->snd_nxt = ack;
            if (acked > d) t->fin_acked = 1;

            /* Karn: a retransmitted segment cannot be timed, because
               there is no telling which copy was acknowledged. */
            if (t->rtt_pending && !t->retries && seq_gt(ack, t->rtt_seq)) {
                rtt_sample(t, (uint32_t)(timer_ms() - t->rtt_started));
                t->rtt_pending = 0;
            }

            t->dupacks = 0;
            if (t->in_recovery) {
                if (seq_le(t->recover, ack)) {
                    /* Everything outstanding at the loss is in: out of
                       recovery at the threshold. */
                    t->in_recovery = 0;
                    t->cwnd = t->ssthresh;
                } else {
                    /* A partial acknowledgement: the next hole. */
                    resend_head(t);
                    t->cwnd = t->cwnd > acked ? t->cwnd - acked + t->mss
                                              : t->mss;
                }
            }

            /* Slow start below the threshold, a segment a round trip
               above it; never past what the buffer could fill. */
            if (t->cwnd && !t->in_recovery) {
                if (t->cwnd < t->ssthresh)
                    t->cwnd += d < t->mss ? d : t->mss;
                else
                    t->cwnd += t->mss * t->mss / t->cwnd + 1;
                if (t->cwnd > TCP_SND_BUF) t->cwnd = TCP_SND_BUF;
            }

            t->retries = 0;
            t->rto_at  = (t->snd_una == t->snd_nxt) ? 0
                                                    : timer_ms() + t->rto;

            if (t->fin_acked) {
                if (t->state == ST_FIN_WAIT_1)   t->state = ST_FIN_WAIT_2;
                else if (t->state == ST_CLOSING) enter_time_wait(t);
                else if (t->state == ST_LAST_ACK) { conn_done(t, 0); return; }
            }
        } else if (ack == t->snd_una && !dlen && t->snd_una != t->snd_max
                   && !(flags & (F_SYN | F_FIN)) && t->snd_len) {
            /* A duplicate: the receiver has something past a hole. */
            if (++t->dupacks == 3 && !t->in_recovery) {
                uint32_t flight = t->snd_max - t->snd_una;

                t->ssthresh = flight / 2 > 2 * t->mss ? flight / 2
                                                      : 2 * t->mss;
                t->cwnd = t->ssthresh + 3 * t->mss;
                t->in_recovery = 1;
                t->recover = t->snd_max;
                resend_head(t);
            } else if (t->in_recovery) {
                t->cwnd += t->mss;      /* one more has left the network */
                if (t->cwnd > TCP_SND_BUF) t->cwnd = TCP_SND_BUF;
            }
        }

        t->snd_wnd = ntoh16(h->window);
    }

    /* ---- what they have sent ---- */

    if (dlen) {
        if (seq == t->rcv_nxt) {
            uint32_t space = TCP_RCV_BUF - t->rcv_len;
            uint32_t n = dlen < space ? dlen : space;

            copy_bytes(t->rcv + t->rcv_len, data, n);
            t->rcv_len += n;
            t->rcv_nxt += n;
            whole = (n == dlen);
            dlen = n;               /* what was actually taken */
        } else {
            /*
             * Out of order, or one already held. There is no queue for
             * it, so it is dropped and re-acknowledged: the duplicate
             * acknowledgement is what tells the peer which segment we
             * are still missing.
             */
            dlen = 0;
            whole = 0;
        }
        ack_now = 1;
    }

    /*
     * Their FIN, which counts only once everything before it is in.
     *
     * BOTH conditions are load-bearing and the second is the subtle
     * one. A segment whose data we only partly took ends at exactly
     * rcv_nxt as far as the arithmetic is concerned, because rcv_nxt
     * moved by what was taken - so the position test alone would accept
     * the FIN of a segment we truncated, and report a clean end of
     * stream on a body with a hole in it. That is the worst failure a
     * TCP can have: not an error, a wrong answer.
     */
    if ((flags & F_FIN) && whole && seq + dlen == t->rcv_nxt) {
        t->rcv_nxt++;
        t->peer_fin = 1;
        ack_now = 1;

        switch (t->state) {
        case ST_ESTABLISHED: t->state = ST_CLOSE_WAIT; break;
        case ST_FIN_WAIT_1:  t->state = ST_CLOSING;    break;
        case ST_FIN_WAIT_2:  enter_time_wait(t);       break;
        default: break;
        }
    }

    if (t->state == ST_CLOSED || t->state == ST_TIME_WAIT) return;

    if (!tcp_push(t) && ack_now)
        tcp_out(t, F_ACK, t->snd_nxt, NULL, 0, 0);
}

/* ------------------------------------------------------------------ */

/*
 * The clock. Retransmission is go-back-N: everything unacknowledged is
 * pushed again from snd_una rather than one segment at a time, which
 * costs bandwidth on a path that drops occasionally and is the simplest
 * thing that certainly makes progress.
 */

static void tcp_tick(void)
{
    DWORD now = timer_ms();
    uint64_t flags = irq_save();
    int i;

    for (i = 0; i < TCP_CONNS; i++) {
        struct tcb *t = &g_tcb[i];

        if (t->state == ST_FREE || t->is_listener) continue;

        if ((t->state == ST_CLOSED || t->state == ST_TIME_WAIT) &&
            t->released && (int32_t)(now - t->reap_at) >= 0) {
            tcb_clear(t);
            continue;
        }

        if (t->released && t->state != ST_CLOSED &&
            t->state != ST_TIME_WAIT && (int32_t)(now - t->orphan_at) >= 0) {
            kprintf("tcp: a closed connection to port %u never finished "
                    "closing (state %d), given up\n",
                    (unsigned)t->peer_port, (int)t->state);
            g_orphans++;
            conn_done(t, -2);
            continue;
        }

        if (!t->rto_at || (int32_t)(now - t->rto_at) < 0) continue;

        if (++t->retries > TCP_RETRIES) {
            conn_done(t, -2);
            continue;
        }

        t->rto *= 2;
        if (t->rto > TCP_RTO_MAX) t->rto = TCP_RTO_MAX;
        t->rtt_pending = 0;

        if (t->state == ST_SYN_SENT) {
            tcp_out(t, F_SYN, t->snd_una, NULL, 0, 1);
        } else if (t->state == ST_SYN_RCVD) {
            tcp_out(t, F_SYN | F_ACK, t->snd_una, NULL, 0, 1);
        } else if (t->snd_len && t->snd_wnd == 0) {
            /*
             * The window is shut, so there is nothing to retransmit and
             * nothing in flight. One byte goes out regardless: the peer
             * must acknowledge it, and that acknowledgement carries the
             * window update whose loss is what got us here.
             */
            tcp_out(t, F_ACK, t->snd_una, t->snd, 1, 0);
        } else {
            /* A timeout is taken as loss: half of what was in flight
               becomes the threshold and the window starts again from
               one segment, RFC 5681 3.1. */
            uint32_t flight = t->snd_max - t->snd_una;

            g_timeouts++;
            t->dupacks = 0;
            t->in_recovery = 0;
            t->ssthresh = flight / 2 > 2 * t->mss ? flight / 2 : 2 * t->mss;
            if (t->cwnd) t->cwnd = t->mss;
            t->snd_nxt  = t->snd_una;
            t->fin_sent = 0;
            t->rto_at   = 0;
            tcp_push(t);
        }

        t->rto_at = now + t->rto;
    }

    irq_restore(flags);
}

static void tcp_thread(void *arg)
{
    (void)arg;

    for (;;) {
        tcp_tick();

        /*
         * The tick is a wake source in its own right and not a hedge:
         * a retransmission, a window that reopened, a connection that
         * timed out and a control block that was reaped all happen
         * here and all change what a poller would see.
         */
        poll_wake();
        thread_sleep(TCP_TICK_MS);
    }
}

int tcp_init(void)
{
    int i;

    for (i = 0; i < TCP_CONNS; i++) tcb_clear(&g_tcb[i]);

    if (g_ticking) return 0;

    /*
     * A thread rather than the timer interrupt. Retransmission has to
     * happen whether or not anyone is waiting inside tcp_recv, so it
     * cannot live in the waiting loops - and a thread may take as long
     * as it likes, where an interrupt handler may not.
     */
    if (!thread_create("tcp", tcp_thread, NULL, 8192)) {
        kprintf("tcp: no thread for the retransmission timer\n");
        return -1;
    }

    g_ticking = 1;
    return 0;
}

/* ------------------------------------------------------------------ */

static uint16_t pick_port(void)
{
    int tries;

    for (tries = 0; tries < 4096; tries++) {
        uint16_t p = g_next_port++;
        int i, taken = 0;

        if (g_next_port < 49152) g_next_port = 49152;

        for (i = 0; i < TCP_CONNS; i++)
            if (g_tcb[i].state != ST_FREE && g_tcb[i].local_port == p)
                taken = 1;

        if (!taken) return p;
    }

    return 0;
}

/*
 * **A CONNECT IN TWO HALVES**, since December 2026: the SYN sent and the
 * handle back at once, and the state asked about afterwards. A caller
 * that may not wait - a Win16 task, which would freeze every other
 * program while it slept here, or a non-blocking socket - begins the
 * connect and asks; tcp_connect is the two with a wait between them.
 */
/* All of them in use: which states, so a leak names itself. */
static void tcp_report_full(void)
{
    int i;

    kprintf("tcp: all %d connections are in use, states", TCP_CONNS);
    for (i = 0; i < TCP_CONNS; i++)
        kprintf(" %d%s", (int)g_tcb[i].state, g_tcb[i].released ? "r" : "");
    kprintf("\n");
}

int tcp_connect_begin(uint32_t ip, uint16_t port)
{
    uint8_t mac[ETH_ALEN];
    struct tcb *t = NULL;
    uint64_t flags;
    int handle = 0;
    int i;

    /* No card is no route anywhere but 127.0.0.1, which needs none:
       refusing that too failed every loopback connect on a machine with
       no network card the driver knows - the EliteBook 820 G3. */
    if (!net_up() && !net_is_loopback(ip)) return -1;

    /*
     * The route first, in thread context, because this is the one place
     * where ARP may have to go out and be waited for. The answer is
     * kept for the life of the connection: nothing after this can wait.
     */
    if (net_route(ip, mac, 2000) != 0) return -2;

    flags = irq_save();

    for (i = 0; i < TCP_CONNS; i++)
        if (g_tcb[i].state == ST_FREE) { t = &g_tcb[i]; break; }

    if (!t) {
        irq_restore(flags);
        tcp_report_full();
        return -3;
    }

    tcb_clear(t);
    t->handle     = handle = g_next_handle++;
    t->peer_ip    = ip;
    t->peer_port  = port;
    t->local_port = pick_port();
    t->mss        = 536;        /* what RFC 1122 says to assume until told */
    t->snd_wnd    = TCP_MSS;    /* a guess, replaced by their SYN's window */
    t->rto        = TCP_RTO_MIN;
    for (i = 0; i < ETH_ALEN; i++) t->next_hop[i] = mac[i];

    /*
     * The initial sequence number. A clock-derived value is what the
     * specification asks for and is NOT a security claim: a stack that
     * has to resist off-path injection needs an unpredictable one, and
     * this is not that.
     */
    t->snd_una = t->snd_nxt = (uint32_t)timer_ms() * 250009u + 0x5A17C0DEu;
    t->state   = ST_SYN_SENT;

    t->rtt_pending = 1;
    t->rtt_started = timer_ms();
    t->rtt_seq     = t->snd_nxt;

    /*
     * **THE SYN IS COUNTED BEFORE IT IS SENT.** Over loopback the whole
     * handshake happens inside tcp_out - the looped SYN is delivered, the
     * listener answers, and that answer is delivered too, all before
     * tcp_out returns - so a SYN-ACK acknowledging the SYN arrived while
     * snd_nxt still said it had not been sent, and was refused. The
     * retransmission thread rescued it by sending the SYN again a moment
     * later, which is why loopback connects worked slowly; before that
     * thread starts - the boot's Win16 checks - they never finished.
     */
    {
        uint32_t iss = t->snd_nxt;

        t->snd_nxt++;           /* the SYN occupies a sequence number */
        t->snd_max = t->snd_nxt;
        t->rto_at = timer_ms() + t->rto;
        tcp_out(t, F_SYN, iss, NULL, 0, 1);
    }

    irq_restore(flags);
    return handle;
}

/* 1 established, 0 still being made, -1 refused or failed - and then the
   handle has been closed. */
int tcp_connect_state(int handle)
{
    uint64_t flags = irq_save();
    struct tcb *t = tcb_by_handle(handle);
    enum tcp_state st = t ? t->state : ST_CLOSED;
    int err = t ? t->error : -1;

    irq_restore(flags);
    if (st == ST_SYN_SENT && !err) return 0;
    if (st == ST_CLOSED || err) { tcp_close(handle); return -1; }
    return 1;
}

int tcp_connect(uint32_t ip, uint16_t port, uint32_t timeout_ms)
{
    int handle = tcp_connect_begin(ip, port), r;
    DWORD deadline = timer_ms() + timeout_ms;

    if (handle < 0) return handle;
    for (;;) {
        r = tcp_connect_state(handle);
        if (r > 0) return handle;
        if (r < 0) return -4;
        if ((int32_t)(timer_ms() - deadline) >= 0) {
            tcp_close(handle);
            return -5;
        }
        thread_sleep(5);
    }
}

/*
 * A listening block. It holds a port and a queue and nothing else: no
 * sequence numbers, no buffers, no timer. What arrives on that port
 * makes connections, and accept hands them out.
 */
int tcp_listen(uint16_t port, int backlog)
{
    uint64_t flags = irq_save();
    struct tcb *t = NULL;
    int handle, i;

    (void)backlog;

    if (tcb_listener(port)) { irq_restore(flags); return -1; }  /* in use */

    for (i = 0; i < TCP_CONNS; i++)
        if (g_tcb[i].state == ST_FREE) { t = &g_tcb[i]; break; }

    if (!t) { irq_restore(flags); return -2; }

    tcb_clear(t);
    t->handle      = handle = g_next_handle++;
    t->local_port  = port;
    t->is_listener = 1;
    t->state       = ST_LISTEN;

    irq_restore(flags);
    return handle;
}

/*
 * The next completed connection, or a wait for one. What comes back is
 * an ordinary handle: nothing downstream can tell a connection that was
 * accepted from one that was dialled, which is the point of the state
 * machine converging on ESTABLISHED from both directions.
 */
int tcp_accept(int handle, uint32_t *peer_ip, uint16_t *peer_port,
               uint32_t timeout_ms)
{
    DWORD deadline = timer_ms() + timeout_ms;

    for (;;) {
        uint64_t flags = irq_save();
        struct tcb *l = tcb_by_handle(handle);
        int got = -1;

        if (!l || !l->is_listener) { irq_restore(flags); return -1; }

        if (l->nbacklog) {
            int i;

            got = l->backlog[0];
            for (i = 1; i < l->nbacklog; i++) l->backlog[i - 1] = l->backlog[i];
            l->nbacklog--;

            {
                struct tcb *c = tcb_by_handle(got);

                if (c) {
                    if (peer_ip) *peer_ip = c->peer_ip;
                    if (peer_port) *peer_port = c->peer_port;
                } else {
                    got = -1;
                }
            }
        }

        irq_restore(flags);

        if (got >= 0) return got;
        if ((int32_t)(timer_ms() - deadline) >= 0) return -2;
        thread_sleep(5);
    }
}

void tcp_rx(uint32_t src_ip, uint32_t dst_ip, const uint8_t *seg, uint32_t len)
{
    tcp_rx_one(src_ip, dst_ip, seg, len);
    poll_wake();
}

/*
 * Readiness, asked of the state machine rather than remembered beside
 * it. Everything here is a question about the tcb as it stands, which
 * is what makes it impossible for a readiness answer to go stale.
 */
/* Bytes received and not yet read: what Winsock's FIONREAD answers. */
int tcp_pending(int handle)
{
    uint64_t flags = irq_save();
    struct tcb *t = tcb_by_handle(handle);
    int n = t && !t->is_listener ? (int)t->rcv_len : 0;

    irq_restore(flags);
    return n;
}

int tcp_poll(int handle)
{
    uint64_t flags = irq_save();
    struct tcb *t = tcb_by_handle(handle);
    int r = 0;

    if (!t) {
        /* A handle nobody holds any more. Readable and hung up, so a
           poller learns it is over rather than waiting for ever. */
        irq_restore(flags);
        return POLLIN | POLLHUP;
    }

    if (t->is_listener) {
        /* A listening socket is "readable" when accept would not
           block. That is the convention every program is written
           against and there is nothing else it could mean. */
        if (t->nbacklog) r |= POLLIN;
        irq_restore(flags);
        return r;
    }

    if (t->error) r |= POLLERR;

    /* Data waiting, or an end of stream to report: read() answering
       zero is a readable event, and a program that polls for input and
       is never told about the close waits for ever. */
    if (t->rcv_len) r |= POLLIN;
    if (t->peer_fin && !t->rcv_len) r |= POLLIN | POLLRDHUP;

    switch (t->state) {
    case ST_ESTABLISHED:
    case ST_CLOSE_WAIT:
        /* Writable while there is room. The send buffer is the only
           thing limiting what is in flight - see the note about
           congestion control in 12.11 - so its free space is the whole
           answer. */
        if (t->snd_len < TCP_SND_BUF) r |= POLLOUT;
        break;

    case ST_SYN_SENT:
    case ST_SYN_RCVD:
        break;                          /* connecting: neither yet */

    case ST_CLOSED:
    case ST_TIME_WAIT:
        r |= POLLIN | POLLHUP;
        break;

    default:
        break;                          /* closing: no longer writable */
    }

    irq_restore(flags);
    return r;
}

/* What a connection's own end is called, which getsockname wants. */
int tcp_local_port(int handle)
{
    uint64_t flags = irq_save();
    struct tcb *t = tcb_by_handle(handle);
    int port = t ? t->local_port : -1;

    irq_restore(flags);
    return port;
}

int tcp_peer(int handle, uint32_t *ip, uint16_t *port)
{
    uint64_t flags = irq_save();
    struct tcb *t = tcb_by_handle(handle);

    if (!t || t->is_listener) { irq_restore(flags); return -1; }
    if (ip) *ip = t->peer_ip;
    if (port) *port = t->peer_port;
    irq_restore(flags);
    return 0;
}

int tcp_send(int handle, const void *data, uint32_t len, uint32_t timeout_ms)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t done = 0;
    DWORD deadline = timer_ms() + timeout_ms;

    while (done < len) {
        uint64_t flags = irq_save();
        struct tcb *t = tcb_by_handle(handle);
        uint32_t room, n;

        if (!t || t->error ||
            (t->state != ST_ESTABLISHED && t->state != ST_CLOSE_WAIT)) {
            irq_restore(flags);
            return done ? (int)done : -1;
        }

        room = TCP_SND_BUF - t->snd_len;
        n = len - done;
        if (n > room) n = room;

        if (n) {
            copy_bytes(t->snd + t->snd_len, p + done, n);
            t->snd_len += n;
            done += n;
            tcp_push(t);
        }

        irq_restore(flags);

        if (done < len) {
            if ((int32_t)(timer_ms() - deadline) >= 0)
                return done ? (int)done : -2;
            thread_sleep(5);
        }
    }

    return (int)done;
}

int tcp_recv(int handle, void *buf, uint32_t len, uint32_t timeout_ms)
{
    uint8_t *out = (uint8_t *)buf;
    DWORD deadline = timer_ms() + timeout_ms;

    for (;;) {
        uint64_t flags = irq_save();
        struct tcb *t = tcb_by_handle(handle);
        uint32_t n;

        if (!t) { irq_restore(flags); return -1; }

        if (t->rcv_len) {
            n = t->rcv_len < len ? t->rcv_len : len;
            copy_bytes(out, t->rcv, n);
            copy_bytes(t->rcv, t->rcv + n, t->rcv_len - n);
            t->rcv_len -= n;

            /*
             * The window update. The peer has stopped and only a
             * segment of ours can start it again: nothing will arrive
             * to prompt one, because we are what it is waiting for.
             *
             * THE TEST IS "CAN THEY USE IT", NOT "IS IT ZERO". A window
             * of a few hundred bytes stops a sender exactly as dead as
             * a window of none - it will not split a segment to fit -
             * so waiting for the advertisement to have been literally
             * zero leaves the connection stalled on the peer's persist
             * timer with a buffer that has been empty for seconds. That
             * is not a hang and it is not an error. It is five seconds
             * per bufferful, and the only way to see it is to look at
             * the packets.
             */
            if (t->adv_wnd < t->mss && rcv_window(t) >= t->mss &&
                (t->state == ST_ESTABLISHED || t->state == ST_FIN_WAIT_1 ||
                 t->state == ST_FIN_WAIT_2))
                tcp_out(t, F_ACK, t->snd_nxt, NULL, 0, 0);

            irq_restore(flags);
            return (int)n;
        }

        /*
         * Nothing buffered: a clean end of stream, an error, or wait.
         * The order matters - data already received outranks a FIN that
         * arrived behind it, which is why this is below the copy.
         */
        if (t->peer_fin) { irq_restore(flags); return 0; }
        if (t->error || t->state == ST_CLOSED) {
            irq_restore(flags);
            return -2;
        }

        irq_restore(flags);

        if ((int32_t)(timer_ms() - deadline) >= 0) return -3;
        thread_sleep(5);
    }
}

int tcp_close(int handle)
{
    uint64_t flags = irq_save();
    struct tcb *t = tcb_by_handle(handle);

    if (!t) { irq_restore(flags); return -1; }

    switch (t->state) {
    case ST_ESTABLISHED:
        t->fin_queued = 1;
        t->state = ST_FIN_WAIT_1;
        tcp_push(t);
        break;
    case ST_CLOSE_WAIT:
        t->fin_queued = 1;
        t->state = ST_LAST_ACK;
        tcp_push(t);
        break;
    case ST_SYN_SENT:
    case ST_SYN_RCVD:
    case ST_LISTEN:
        /* Nothing was established, so there is nothing to shut down
           politely and no TIME_WAIT to serve. A listener also takes its
           unaccepted connections with it, which is what closing one
           means. */
        if (t->is_listener) {
            int i;

            for (i = 0; i < t->nbacklog; i++) {
                struct tcb *c = tcb_by_handle(t->backlog[i]);

                if (c) conn_done(c, -1);
            }
            t->nbacklog = 0;
        }
        conn_done(t, t->error);
        break;
    default:
        break;
    }

    /*
     * The handle is dead from here; the control block is not. Our FIN
     * has to be acknowledged, theirs has to arrive, and a TIME_WAIT has
     * to sit out long enough to absorb a late segment. The tick reaps
     * it.
     *
     * TWICE THE MSL IS TWENTY SECONDS HERE, not the specified four
     * minutes. Four minutes is sized for a network that can hold a
     * segment that long; twenty seconds holds a control block for a
     * defensible time instead of making a boot check unrunnable. It is
     * a deliberate deviation and wants revisiting before anything opens
     * connections in a loop.
     */
    t->released = 1;
    t->orphan_at = timer_ms() + TCP_ORPHAN_MS;
    if (t->state == ST_CLOSED && !t->reap_at) t->reap_at = timer_ms();

    irq_restore(flags);
    return 0;
}

/*
 * The orphan rule, checked without a network: two closed connections
 * left in FIN_WAIT_2 as a lost FIN leaves them, one past its deadline
 * and one not. The tick must drop the first and keep the second -
 * which is what says the deadline, rather than any FIN_WAIT_2, is what
 * it acts on.
 */
void tcp_orphan_selftest(void)
{
    uint64_t flags = irq_save();
    struct tcb *a = NULL, *b = NULL;
    int i, score = 0;

    for (i = 0; i < TCP_CONNS; i++)
        if (g_tcb[i].state == ST_FREE) {
            if (!a) a = &g_tcb[i];
            else if (!b) { b = &g_tcb[i]; break; }
        }
    if (!a || !b) {
        irq_restore(flags);
        kprintf("tcp: orphan selftest skipped, no free slots\n");
        return;
    }
    tcb_clear(a);
    tcb_clear(b);
    a->state = b->state = ST_FIN_WAIT_2;
    a->handle = g_next_handle++;
    b->handle = g_next_handle++;
    a->released = b->released = 1;
    a->peer_port = b->peer_port = 443;
    a->orphan_at = timer_ms() - 1;
    b->orphan_at = timer_ms() + TCP_ORPHAN_MS;
    irq_restore(flags);

    tcp_tick();                 /* drops a: CLOSED, reaped now */
    if (a->state == ST_CLOSED || a->state == ST_FREE) score |= 1;
    if (b->state == ST_FIN_WAIT_2) score |= 2;
    tcp_tick();                 /* and the next tick frees its slot */
    if (a->state == ST_FREE) score |= 4;

    flags = irq_save();
    tcb_clear(b);
    irq_restore(flags);
    kprintf("tcp: orphan selftest %s, %d of 7\n", score == 7 ? "OK" : "WRONG",
            score);
}
