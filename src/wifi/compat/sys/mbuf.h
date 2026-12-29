/*
 * mbufs, simplified: every mbuf owns one contiguous buffer in the LOW
 * arena, so mtod() is an address a card can DMA to. A chain is still a
 * chain - net80211's CCMP builds one - and bus_dmamap_load_mbuf refuses
 * one with EFBIG, which is exactly what makes the Intel drivers call
 * m_defrag and try again. See compat/bsd.h.
 *
 * Copyright (c) 2026 the Mullion authors. MIT licence, as the tree.
 */
#ifndef WIFI_SYS_MBUF_H
#define WIFI_SYS_MBUF_H

#include "bsd.h"

#define MSIZE       256
#define MLEN        (MSIZE - 64)
#define MHLEN       MLEN
#define MINCLSIZE   (MHLEN + 1)
#define MCLBYTES    2048
#define MAXMCLBYTES (64 * 1024)

#define M_EXT       0x0001
#define M_PKTHDR    0x0002
#define M_EOR       0x0004
#define M_BCAST     0x0100
#define M_MCAST     0x0200
#define M_VLANTAG   0x0020
#define M_FLOWID    0x4000      /* ph_flowid holds the card's hash */
#define M_PROTO1    0x0010
#define M_DONTWAIT  M_NOWAIT
#define M_WAIT      M_WAITOK

#define MT_DATA     1
#define MT_HEADER   2
#define MT_CONTROL  3

#define M_COPYALL   1000000000

struct ifnet;

struct pkthdr {
    int       len;
    void     *ph_cookie;
    uint16_t  ether_vtag;
    uint16_t  csum_flags;
    uint16_t  ph_mss;       /* TSO, which nothing here asks a card for */
    uint16_t  ph_flowid;
    unsigned  ph_ifidx;
    unsigned  ph_rtableid;
    uint8_t   ph_loopcnt;
};

struct mbuf {
    struct mbuf  *m_next;
    struct mbuf  *m_nextpkt;
    caddr_t       m_data;
    int           m_len;
    int           m_flags;
    int           m_type;
    struct pkthdr m_pkthdr;
    struct { unsigned ext_size; } m_ext;    /* m_size, for M_EXT */
    uint8_t      *m_buf;        /* the buffer m_data points into */
    unsigned      m_size;       /* how big it is */
};

#define mtod(m, t)  ((t)((m)->m_data))
#define M_LEADINGSPACE(m)  ((int)((m)->m_data - (caddr_t)(m)->m_buf))
#define M_TRAILINGSPACE(m) ((int)((m)->m_size) - M_LEADINGSPACE(m) - (m)->m_len)
#define m_trailingspace(m) M_TRAILINGSPACE(m)
#define m_leadingspace(m)  M_LEADINGSPACE(m)
#define M_READONLY(m) 0

struct mbuf *m_get(int how, int type);
struct mbuf *m_gethdr(int how, int type);
struct mbuf *m_clget(struct mbuf *m, int how, unsigned size);
#define MGET(m, how, type)    ((m) = m_get((how), (type)))
#define MGETHDR(m, how, type) ((m) = m_gethdr((how), (type)))
#define MCLGET(m, how)        ((void)m_clget((m), (how), MCLBYTES))
#define MCLGETL(m, how, size) m_clget((m), (how), (size))
#define MH_ALIGN(m, len) ((m)->m_data += (MHLEN - (len)) & ~(sizeof(long) - 1))
void         m_align(struct mbuf *m, int len);
struct mbuf *m_free(struct mbuf *m);
void         m_freem(struct mbuf *m);
void         m_adj(struct mbuf *m, int len);
struct mbuf *m_pullup(struct mbuf *m, int len);
void         m_copydata(struct mbuf *m, int off, int len, void *cp);
int          m_copyback(struct mbuf *m, int off, int len, const void *cp,
                        int how);
struct mbuf *m_prepend(struct mbuf *m, int len, int how);
#define M_PREPEND(m, plen, how) ((m) = m_prepend((m), (plen), (how)))
struct mbuf *m_dup_pkt(struct mbuf *m, unsigned adj, int how);
struct mbuf *m_copym(struct mbuf *m, int off, int len, int how);
int          m_dup_pkthdr(struct mbuf *to, struct mbuf *from, int how);
int          m_defrag(struct mbuf *m, int how);
void         m_cat(struct mbuf *m, struct mbuf *n);
struct mbuf *m_split(struct mbuf *m, int len, int how);
struct mbuf *m_makespace(struct mbuf *m, int skip, int hlen, int *off);
struct mbuf *m_getptr(struct mbuf *m, int loc, int *off);
int          m_length(struct mbuf *m);
struct m_tag { int m_tag_id; };
#define PACKET_TAG_DLT 0x0100
#define m_tag_find(m, t, p) ((struct m_tag *)0)
#define M_MOVE_PKTHDR(to, from) m_dup_pkthdr((to), (from), M_NOWAIT)

/* A list and a queue of packets, linked by m_nextpkt. */
struct mbuf_list {
    struct mbuf *ml_head;
    struct mbuf *ml_tail;
    unsigned     ml_len;
};
#define MBUF_LIST_INITIALIZER() { NULL, NULL, 0 }
void         ml_init(struct mbuf_list *ml);
void         ml_enqueue(struct mbuf_list *ml, struct mbuf *m);
struct mbuf *ml_dequeue(struct mbuf_list *ml);
unsigned     ml_purge(struct mbuf_list *ml);
#define ml_len(ml)   ((ml)->ml_len)
#define ml_empty(ml) ((ml)->ml_len == 0)
#define MBUF_LIST_FIRST(ml) ((ml)->ml_head)
#define MBUF_LIST_NEXT(m)   ((m)->m_nextpkt)
#define MBUF_LIST_FOREACH(ml, m) \
    for ((m) = MBUF_LIST_FIRST(ml); (m) != NULL; (m) = MBUF_LIST_NEXT(m))

struct mbuf_queue {
    struct mbuf_list mq_list;
    unsigned         mq_maxlen;
    unsigned         mq_drops;
};
#define MBUF_QUEUE_INITIALIZER(m, ipl) { MBUF_LIST_INITIALIZER(), (m), 0 }
void         mq_init(struct mbuf_queue *mq, unsigned maxlen, int ipl);
int          mq_enqueue(struct mbuf_queue *mq, struct mbuf *m);
struct mbuf *mq_dequeue(struct mbuf_queue *mq);
unsigned     mq_purge(struct mbuf_queue *mq);
#define mq_len(mq)     ((mq)->mq_list.ml_len)
#define mq_empty(mq)   ((mq)->mq_list.ml_len == 0)
#define mq_full(mq)    ((mq)->mq_list.ml_len >= (mq)->mq_maxlen)
#define mq_drops(mq)   ((mq)->mq_drops)
void         mq_delist(struct mbuf_queue *mq, struct mbuf_list *ml);

/* Checksum offload, both ways: net.c computes its own and sets none of
   the OUT flags, and ignores the IN ones a card reports. */
#define M_IPV4_CSUM_OUT    0x0001
#define M_TCP_CSUM_OUT     0x0002
#define M_UDP_CSUM_OUT     0x0004
#define M_IPV4_CSUM_IN_OK  0x0008
#define M_TCP_CSUM_IN_OK   0x0020
#define M_UDP_CSUM_IN_OK   0x0080
#define M_TCP_TSO          0x8000
#endif
