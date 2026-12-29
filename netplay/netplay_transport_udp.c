/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64Plus-Next - netplay_transport_udp.c                             *
 *   UDP transport (BSD sockets) + multicast discovery for local netplay.    *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

/*
 * v1 scope: POSIX sockets (Android/Linux - the task's platform priority).
 * On _WIN32 this compiles to a stub that reports "unsupported", so existing
 * Windows builds keep working without a new link dependency (ws2_32).
 * Windows netplay is a documented limitation; porting this file is
 * straightforward (same BSD socket API + WSAStartup + -lws2_32).
 */

/* Expose POSIX socket/fcntl declarations even under strict -std=c11. */
#if !defined(_WIN32)
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
/* struct ip_mreq / IP_ADD_MEMBERSHIP / IP_MULTICAST_* are BSD extensions:
 * glibc hides them unless _DEFAULT_SOURCE (or _GNU_SOURCE) is visible. */
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE 1
#endif
#endif

#include <string.h>
#include <stdlib.h>
#include "netplay_transport.h"
#include "netplay_proto.h"

#ifdef _WIN32

/* ---- Windows stub: netplay transport unsupported in v1 ---- */

#include <stdio.h>

typedef struct { int dummy; } udp_ctx_t;

static int udp_send_stub(np_transport_t *t, const uint8_t *d, size_t l, const np_addr_t *a)
{ (void)t; (void)d; (void)l; (void)a; return -1; }
static int udp_recv_stub(np_transport_t *t, uint8_t *b, size_t c, np_addr_t *s, int64_t *u)
{ (void)t; (void)b; (void)c; (void)s; (void)u; return -1; }
static void udp_destroy_stub(np_transport_t *t) { (void)t; }

np_transport_t *np_transport_udp_create(int bind_port, int multicast,
                                        uint16_t mcast_port, char **err)
{
   (void)bind_port; (void)multicast; (void)mcast_port;
   if (err) *err = "netplay UDP transport is not available on this build (Windows)";
   return NULL;
}

bool np_addr_parse_v4(const char *ip, uint16_t port, np_addr_t *out)
{
   /* Minimal: accept dotted quad only (no DNS resolution in v1). */
   if (ip == NULL || out == NULL) return false;
   unsigned a, b, c, d;
   if (sscanf(ip, "%u.%u.%u.%u", &a, &b, &c, &d) != 4) return false;
   if (a > 255 || b > 255 || c > 255 || d > 255) return false;
   /* Convention: addr_be is the big-endian numeric value (10.0.0.1 ==
    * 0x0A000001 on every host). */
   out->addr_be = (a << 24) | (b << 16) | (c << 8) | d;
   out->port = port;
   return true;
}

#else /* POSIX */

#include <stdio.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

typedef struct
{
   int sockfd;
   int multicast;
   struct ip_mreq mreq;
   struct sockaddr_in mcast_dst;
} udp_ctx_t;

static const np_transport_ops_t udp_ops;

static void set_nonblocking(int fd)
{
   int flags = fcntl(fd, F_GETFL, 0);
   if (flags >= 0)
      fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

static int udp_send(np_transport_t *t, const uint8_t *data, size_t len,
                    const np_addr_t *dst)
{
   udp_ctx_t *c = (udp_ctx_t *)t->ctx;
   if (!c || c->sockfd < 0 || !data || !dst)
      return -1;

   struct sockaddr_in sa;
   memset(&sa, 0, sizeof(sa));
   sa.sin_family = AF_INET;
   /* addr_be holds the big-endian numeric value; s_addr wants network order. */
   sa.sin_addr.s_addr = htonl(dst->addr_be);
   sa.sin_port = htons(dst->port);

   ssize_t n = sendto(c->sockfd, data, len, 0,
                      (struct sockaddr *)&sa, sizeof(sa));
   if (n < 0)
   {
      if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
         return 0; /* non-blocking: would block; treat as sent-later (drop for UDP v1) */
      return -1;
   }
   return (int)n;
}

static int udp_recv(np_transport_t *t, uint8_t *buf, size_t bufcap,
                    np_addr_t *src, int64_t *out_recv_us)
{
   udp_ctx_t *c = (udp_ctx_t *)t->ctx;
   if (!c || c->sockfd < 0 || !buf || bufcap < NP_TRANSPORT_MIN_RECV_BUF)
      return -1;

   struct sockaddr_in sa;
   socklen_t slen = sizeof(sa);
   ssize_t n = recvfrom(c->sockfd, buf, bufcap, 0,
                        (struct sockaddr *)&sa, &slen);
   if (n < 0)
   {
      if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
         return 0;
      return -1;
   }
   if (src)
   {
      /* s_addr (network order) -> big-endian numeric value convention. */
      src->addr_be = ntohl(sa.sin_addr.s_addr);
      src->port = ntohs(sa.sin_port);
   }
   if (out_recv_us)
      *out_recv_us = np_monotonic_us();
   return (int)n;
}

static int udp_multicast_join(np_transport_t *t, const char *group,
                              uint16_t port)
{
   udp_ctx_t *c = (udp_ctx_t *)t->ctx;
   if (!c || c->sockfd < 0 || !group)
      return -1;

   memset(&c->mreq, 0, sizeof(c->mreq));
   if (inet_pton(AF_INET, group, &c->mreq.imr_multiaddr) != 1)
      return -1;
   c->mreq.imr_interface.s_addr = htonl(INADDR_ANY);

   if (setsockopt(c->sockfd, IPPROTO_IP, IP_ADD_MEMBERSHIP,
                  &c->mreq, sizeof(c->mreq)) < 0)
      return -1;

   memset(&c->mcast_dst, 0, sizeof(c->mcast_dst));
   c->mcast_dst.sin_family = AF_INET;
   c->mcast_dst.sin_addr = c->mreq.imr_multiaddr;
   c->mcast_dst.sin_port = htons(port);
   c->multicast = 1;
   return 0;
}

static int udp_multicast_send(np_transport_t *t, const uint8_t *data,
                              size_t len, uint16_t port)
{
   udp_ctx_t *c = (udp_ctx_t *)t->ctx;
   if (!c || !c->multicast || !data)
      return -1;
   struct sockaddr_in dst = c->mcast_dst;
   dst.sin_port = htons(port);
   ssize_t n = sendto(c->sockfd, data, len, 0,
                      (struct sockaddr *)&dst, sizeof(dst));
   return (n < 0) ? -1 : (int)n;
}

static void udp_destroy(np_transport_t *t)
{
   if (!t)
      return;
   udp_ctx_t *c = (udp_ctx_t *)t->ctx;
   if (c)
   {
      if (c->sockfd >= 0)
         close(c->sockfd);
      free(c);
   }
   free(t);
}

static const np_transport_ops_t udp_ops = {
   udp_send,
   udp_recv,
   udp_multicast_join,
   udp_multicast_send,
   udp_destroy,
   NULL
};

np_transport_t *np_transport_udp_create(int bind_port, int multicast,
                                        uint16_t mcast_port, char **err)
{
   if (err) *err = NULL;

   int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
   if (fd < 0)
   {
      if (err) { char m[128]; snprintf(m, sizeof(m), "socket(): %s", strerror(errno)); *err = strdup(m); }
      return NULL;
   }

   int one = 1;
   setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

   struct sockaddr_in sa;
   memset(&sa, 0, sizeof(sa));
   sa.sin_family = AF_INET;
   sa.sin_addr.s_addr = htonl(INADDR_ANY);
   sa.sin_port = htons((uint16_t)bind_port);
   if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0)
   {
      if (err) { char m[128]; snprintf(m, sizeof(m), "bind(%d): %s", bind_port, strerror(errno)); *err = strdup(m); }
      close(fd);
      return NULL;
   }

   set_nonblocking(fd);

   udp_ctx_t *c = (udp_ctx_t *)calloc(1, sizeof(udp_ctx_t));
   if (!c)
   {
      if (err) *err = strdup("out of memory");
      close(fd);
      return NULL;
   }
   c->sockfd = fd;

   np_transport_t *t = (np_transport_t *)calloc(1, sizeof(np_transport_t));
   if (!t)
   {
      if (err) *err = strdup("out of memory");
      close(fd);
      free(c);
      return NULL;
   }
   t->ops = &udp_ops;
   t->ctx = c;

   if (multicast)
   {
      /* Allow loopback delivery for same-device testing. */
      int loop = 1;
      setsockopt(fd, IPPROTO_IP, IP_MULTICAST_LOOP, &loop, sizeof(loop));
      unsigned char ttl = 2; /* stay on the local link */
      setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
      if (udp_multicast_join(t, NP_MULTICAST_GROUP, mcast_port) < 0 && err)
      {
         /* Non-fatal: discovery is best-effort; manual IP fallback remains. */
      }
   }
   return t;
}

bool np_addr_parse_v4(const char *ip, uint16_t port, np_addr_t *out)
{
   if (ip == NULL || out == NULL)
      return false;
   if (ip[0] == '\0' || strcmp(ip, "auto") == 0 || strcmp(ip, "0.0.0.0") == 0)
   {
      out->addr_be = 0; /* INADDR_ANY == 0 in the big-endian numeric form */
      out->port = port;
      return true;
   }
   struct in_addr a;
   if (inet_pton(AF_INET, ip, &a) != 1)
      return false;
   /* s_addr (network order) -> big-endian numeric value convention. */
   out->addr_be = ntohl(a.s_addr);
   out->port = port;
   return true;
}

/* np_addr_format lives in netplay_proto.c (portable, no inet dependencies). */

#endif /* _WIN32 */
