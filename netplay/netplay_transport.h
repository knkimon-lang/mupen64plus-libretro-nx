/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64Plus-Next - netplay_transport.h                                 *
 *   Transport abstraction for the local netplay session layer.              *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

/*
 * The session layer is transport-agnostic: unit tests inject in-memory
 * loopback transports (with deterministic drop/delay/reorder), while the
 * real build injects the BSD-socket UDP transport (netplay_transport_udp.c).
 *
 * Contract:
 *   - send() is non-blocking and returns the number of bytes sent or -1.
 *   - recv() is non-blocking: returns 1 and fills *out_recv_us (monotonic
 *     microseconds) when a datagram was received, 0 when the queue is empty,
 *     -1 on error.
 *   - All addresses are IPv4 in network byte order.
 */

#ifndef NETPLAY_TRANSPORT_H
#define NETPLAY_TRANSPORT_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
   uint32_t addr_be;   /* IPv4 address, network byte order */
   uint16_t port;      /* host byte order */
} np_addr_t;

#define NP_ADDR_NONE ((np_addr_t){0, 0})

/* Audit F8 - receive-buffer contract: transport implementations MUST accept
 * bufcaps of at least this size (the UDP transport enforces it; the
 * in-memory loopback/test transports have no lower limit). The session
 * layer sizes its poll buffer from this and compile-time asserts the
 * pairing, so a silent contract mismatch can never ship again. */
#define NP_TRANSPORT_MIN_RECV_BUF 2048

typedef struct np_transport np_transport_t;

typedef struct {
   int  (*send)(np_transport_t *t, const uint8_t *data, size_t len,
                const np_addr_t *dst);
   int  (*recv)(np_transport_t *t, uint8_t *buf, size_t bufcap,
                np_addr_t *src, int64_t *out_recv_us);
   /* Multicast discovery (optional; NULL when unsupported). */
   int  (*multicast_join)(np_transport_t *t, const char *group, uint16_t port);
   int  (*multicast_send)(np_transport_t *t, const uint8_t *data, size_t len,
                          uint16_t port);
   void (*destroy)(np_transport_t *t);
   void *ctx;
} np_transport_ops_t;

struct np_transport {
   const np_transport_ops_t *ops;
   void *ctx;
};

static inline int np_send(np_transport_t *t, const uint8_t *data, size_t len,
                          const np_addr_t *dst)
{
   return (t && t->ops && t->ops->send) ? t->ops->send(t, data, len, dst) : -1;
}

static inline int np_recv(np_transport_t *t, uint8_t *buf, size_t bufcap,
                          np_addr_t *src, int64_t *out_recv_us)
{
   return (t && t->ops && t->ops->recv) ? t->ops->recv(t, buf, bufcap, src, out_recv_us) : -1;
}

static inline int np_multicast_join(np_transport_t *t, const char *group,
                                    uint16_t port)
{
   return (t && t->ops && t->ops->multicast_join) ? t->ops->multicast_join(t, group, port) : -1;
}

static inline int np_multicast_send(np_transport_t *t, const uint8_t *data,
                                    size_t len, uint16_t port)
{
   return (t && t->ops && t->ops->multicast_send) ? t->ops->multicast_send(t, data, len, port) : -1;
}

static inline void np_transport_destroy(np_transport_t *t)
{
   if (t && t->ops && t->ops->destroy)
      t->ops->destroy(t);
}

/* --- real UDP transport (BSD sockets; stub on _WIN32) ------------------ */

/* Create a bound UDP transport.
 *   bind_port: local port to bind (0 = ephemeral)
 *   multicast: join the discovery group on `mcast_port` when true
 * Returns NULL on failure. The transport is non-blocking. */
np_transport_t *np_transport_udp_create(int bind_port, int multicast,
                                        uint16_t mcast_port, char **err);

/* IPv4 dotted string ("192.168.1.5") -> np_addr_t. Returns false on error.
 * Accepts "auto"/NULL/"" meaning "any/all" (INADDR_ANY) for bind use. */
bool np_addr_parse_v4(const char *ip, uint16_t port, np_addr_t *out);

/* Format an address for logging (portable; implemented in netplay_proto.c). */
void np_addr_format(const np_addr_t *a, char *buf, size_t bufcap);

#ifdef __cplusplus
}
#endif

#endif /* NETPLAY_TRANSPORT_H */
