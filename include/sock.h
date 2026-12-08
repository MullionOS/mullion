#ifndef SOCK_H
#define SOCK_H

#include "types.h"

/*
 * BSD sockets, over the TCP and UDP from milestone 12.11.
 *
 * This is deliberately an API layer and not a protocol stack. The
 * protocols already exist and are already tested; what was missing was
 * the shape every program in the world expects to find them in - and
 * that shape is forty years old, is what libuv and curl and musl's own
 * resolver are written against, and is not negotiable if the point is
 * to run software nobody here wrote.
 *
 * ONE ADDRESS FAMILY: AF_INET. No AF_UNIX, which means no socketpair
 * and no local sockets - a real gap, since that is how a multi-process
 * browser talks to itself, and one that belongs with execve in 12.20
 * rather than here.
 *
 * ONE THING THAT IS NOT AN API LAYER: listen and accept. Our TCP had no
 * passive open at all - 12.11 built a client - so that is new protocol
 * work in tcp.c, and loopback in net.c exists so that it can be tested
 * without another machine.
 */

#define AF_INET      2
#define SOCK_STREAM  1
#define SOCK_DGRAM   2
#define SOCK_NONBLOCK 04000
#define SOCK_CLOEXEC  02000000

#define SOL_SOCKET   1
#define SO_REUSEADDR 2
#define SO_ERROR     4
#define SO_SNDBUF    7
#define SO_RCVBUF    8

#define SHUT_RD   0
#define SHUT_WR   1
#define SHUT_RDWR 2

#define IPPROTO_TCP 6
#define IPPROTO_UDP 17

/* The wire form, which is an ABI: a program casts its own definition
   onto this. The port and the address are in NETWORK order inside it,
   which is the single most common source of a socket bug. */
struct sockaddr_in {
    uint16_t sin_family;
    uint16_t sin_port;
    uint32_t sin_addr;
    uint8_t  sin_zero[8];
};

void sock_boot(void);

/* Every one returns a negative errno, like the rest of the fd layer. */
int64_t sock_create(int domain, int type, int protocol);
int64_t sock_bind(int s, const struct sockaddr_in *sa);
int64_t sock_listen(int s, int backlog);
int64_t sock_accept(int s, struct sockaddr_in *from);
int64_t sock_connect(int s, const struct sockaddr_in *sa);
int64_t sock_send(int s, const void *buf, uint64_t len, int flags,
                  const struct sockaddr_in *to);
int64_t sock_recv(int s, void *buf, uint64_t len, int flags,
                  struct sockaddr_in *from);
int64_t sock_shutdown(int s, int how);
int64_t sock_name(int s, struct sockaddr_in *out, int peer);
/* What this socket could do right now, in poll's own bits. */
int64_t sock_poll(int s);
/* Bytes a read would take now: a stream's buffer, or the next datagram. */
int64_t sock_pending(int s);
/* A socket made non-blocking or blocking after the fact - an accepted
   one, which is blocking whatever its listener was. */
void    sock_set_nonblock(int s, int on);

int64_t sock_setopt(int s, int level, int opt, const void *val, uint32_t len);
int64_t sock_getopt(int s, int level, int opt, void *val, uint32_t *len);
void    sock_destroy(int s);

#endif
