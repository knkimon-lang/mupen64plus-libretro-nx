/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64Plus-Next - tests/loopback_transport.c                         *
 *   In-memory bus transport for deterministic netplay session testing.     *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include <string.h>
#include <stdlib.h>
#include "loopback_transport.h"
#include "netplay_proto.h"

#define LB_MAX_QUEUED 256

typedef struct lb_pkt {
   struct lb_pkt *next;
   np_addr_t src;
   np_addr_t dst;      /* intended destination (used by the hold path) */
   uint8_t   data[NP_MAX_PACKET];
   size_t    len;
   int64_t   t;
} lb_pkt_t;

/* Forward declaration of the ops table (defined at the bottom). */
static const np_transport_ops_t lb_ops;

typedef struct lb_endpoint {
   np_addr_t addr;
   int       used;
   int       multicast;      /* joined the discovery group */
   lb_pkt_t *rx_head, *rx_tail;
   unsigned  rx_count;
} lb_endpoint_t;

typedef struct lb_ctx {
   lb_bus_t     *bus;
   unsigned      slot;
   np_transport_t *self;
} lb_ctx_t;

struct lb_bus {
   lb_endpoint_t ep[LB_MAX_ENDPOINTS];
   unsigned      ep_count;
   unsigned      drop_mask;    /* bits: drop next N packets from these slots */
   unsigned      drop_count;
   int           hold_mask;    /* bits: hold packets from these slots */
   lb_pkt_t     *held_head, *held_tail;
   unsigned      sent[LB_MAX_ENDPOINTS];
   unsigned      dropped;
};

/* ------------------------------------------------------------------ */

static lb_pkt_t *pkt_alloc(const np_addr_t *src, const np_addr_t *dst,
                           const uint8_t *data, size_t len)
{
   if (len > NP_MAX_PACKET)
      return NULL;
   lb_pkt_t *p = (lb_pkt_t *)calloc(1, sizeof(lb_pkt_t));
   if (!p)
      return NULL;
   p->src = *src;
   if (dst)
      p->dst = *dst;
   memcpy(p->data, data, len);
   p->len = len;
   p->t = np_monotonic_us();
   return p;
}

static void enqueue(lb_endpoint_t *ep, lb_pkt_t *p)
{
   if (ep->rx_count >= LB_MAX_QUEUED)
   {
      /* overflow: drop oldest to stay bounded */
      lb_pkt_t *n = ep->rx_head;
      if (n)
      {
         ep->rx_head = n->next;
         if (!ep->rx_head) ep->rx_tail = NULL;
         free(n);
         ep->rx_count--;
      }
   }
   p->next = NULL;
   if (ep->rx_tail) ep->rx_tail->next = p;
   else ep->rx_head = p;
   ep->rx_tail = p;
   ep->rx_count++;
}

lb_bus_t *lb_bus_create(void)
{
   return (lb_bus_t *)calloc(1, sizeof(lb_bus_t));
}

void lb_bus_destroy(lb_bus_t *bus)
{
   if (!bus)
      return;
   for (unsigned i = 0; i < bus->ep_count; ++i)
   {
      lb_pkt_t *p = bus->ep[i].rx_head;
      while (p)
      {
         lb_pkt_t *n = p->next;
         free(p);
         p = n;
      }
      bus->ep[i].rx_head = bus->ep[i].rx_tail = NULL;
   }
   lb_pkt_t *p = bus->held_head;
   while (p)
   {
      lb_pkt_t *n = p->next;
      free(p);
      p = n;
   }
   free(bus);
}

np_transport_t *lb_endpoint_create(lb_bus_t *bus, np_addr_t addr,
                                   int multicast_joined)
{
   if (!bus || bus->ep_count >= LB_MAX_ENDPOINTS)
      return NULL;

   unsigned slot = bus->ep_count;
   bus->ep[slot].addr = addr;
   bus->ep[slot].used = 1;
   bus->ep[slot].multicast = multicast_joined ? 1 : 0;
   bus->ep_count++;

   lb_ctx_t *c = (lb_ctx_t *)calloc(1, sizeof(lb_ctx_t));
   if (!c)
      return NULL;
   c->bus = bus;
   c->slot = slot;

   np_transport_t *t = (np_transport_t *)calloc(1, sizeof(np_transport_t));
   if (!t)
   {
      free(c);
      return NULL;
   }
   c->self = t;
   t->ctx = c;

   t->ops = &lb_ops;
   return t;
}

/* --- delivery helpers -------------------------------------------------- */

static void deliver_to_addr(lb_bus_t *bus, const np_addr_t *dst,
                            const np_addr_t *src, const uint8_t *data,
                            size_t len)
{
   for (unsigned i = 0; i < bus->ep_count; ++i)
   {
      lb_endpoint_t *ep = &bus->ep[i];
      if (!ep->used)
         continue;
      if (ep->addr.addr_be == dst->addr_be && ep->addr.port == dst->port)
      {
         lb_pkt_t *p = pkt_alloc(src, dst, data, len);
         if (p)
            enqueue(ep, p);
         return;
      }
   }
   /* unknown destination: silently drop (like a real LAN) */
}

static void deliver_multicast(lb_bus_t *bus, unsigned sender_slot,
                              const np_addr_t *src, const uint8_t *data,
                              size_t len)
{
   for (unsigned i = 0; i < bus->ep_count; ++i)
   {
      lb_endpoint_t *ep = &bus->ep[i];
      if (!ep->used || !ep->multicast || i == sender_slot)
         continue;
      lb_pkt_t *p = pkt_alloc(src, &ep->addr, data, len);
      if (p)
         enqueue(ep, p);
   }
}

/* --- transport ops ------------------------------------------------------ */

static int lb_send(np_transport_t *t, const uint8_t *data, size_t len,
                   const np_addr_t *dst)
{
   lb_ctx_t *c = (lb_ctx_t *)t->ctx;
   if (!c || !data || !dst || len == 0 || len > NP_MAX_PACKET)
      return -1;
   lb_bus_t *bus = c->bus;
   bus->sent[c->slot]++;

   /* loss simulation */
   if (bus->drop_count > 0 && (bus->drop_mask & (1u << c->slot)))
   {
      bus->drop_count--;
      bus->dropped++;
      return (int)len;
   }

   /* reorder simulation: hold the packet until lb_bus_release() */
   if (bus->hold_mask & (1 << c->slot))
   {
      lb_pkt_t *p = pkt_alloc(&c->bus->ep[c->slot].addr, dst, data, len);
      if (!p)
         return -1;
      p->next = NULL;
      if (bus->held_tail) bus->held_tail->next = p;
      else bus->held_head = p;
      bus->held_tail = p;
      return (int)len;
   }

   /* multicast marker address (addr_be == 0) => group delivery */
   if (dst->addr_be == 0)
      deliver_multicast(bus, c->slot, &c->bus->ep[c->slot].addr, data, len);
   else
      deliver_to_addr(bus, dst, &c->bus->ep[c->slot].addr, data, len);

   return (int)len;
}

static int lb_recv(np_transport_t *t, uint8_t *buf, size_t bufcap,
                   np_addr_t *src, int64_t *out_recv_us)
{
   lb_ctx_t *c = (lb_ctx_t *)t->ctx;
   if (!c)
      return -1;
   lb_endpoint_t *ep = &c->bus->ep[c->slot];

   lb_pkt_t *p = ep->rx_head;
   if (!p)
      return 0; /* queue empty */

   ep->rx_head = p->next;
   if (!ep->rx_head)
      ep->rx_tail = NULL;
   ep->rx_count--;

   if (src)
      *src = p->src;
   size_t n = p->len < bufcap ? p->len : bufcap;
   memcpy(buf, p->data, n);
   if (out_recv_us)
      *out_recv_us = p->t;
   free(p);
   return (int)n;
}

static int lb_multicast_join(np_transport_t *t, const char *group,
                             uint16_t port)
{
   lb_ctx_t *c = (lb_ctx_t *)t->ctx;
   (void)group; (void)port;
   if (!c)
      return -1;
   c->bus->ep[c->slot].multicast = 1;
   return 0;
}

static int lb_multicast_send(np_transport_t *t, const uint8_t *data,
                             size_t len, uint16_t port)
{
   lb_ctx_t *c = (lb_ctx_t *)t->ctx;
   if (!c || !data)
      return -1;
   (void)port;
   deliver_multicast(c->bus, c->slot, &c->bus->ep[c->slot].addr, data, len);
   return (int)len;
}

static void lb_destroy(np_transport_t *t)
{
   if (!t)
      return;
   lb_ctx_t *c = (lb_ctx_t *)t->ctx;
   if (c)
   {
      /* detach endpoint so the bus can be destroyed independently */
      lb_bus_t *bus = c->bus;
      if (bus && c->slot < bus->ep_count)
      {
         lb_endpoint_t *ep = &bus->ep[c->slot];
         lb_pkt_t *p = ep->rx_head;
         while (p) { lb_pkt_t *n = p->next; free(p); p = n; }
         ep->rx_head = ep->rx_tail = NULL;
         ep->rx_count = 0;
         ep->used = 0;
      }
      free(c);
   }
   free(t);
}

static const np_transport_ops_t lb_ops = {
   lb_send,
   lb_recv,
   lb_multicast_join,
   lb_multicast_send,
   lb_destroy,
   NULL
};

/* --- test control -------------------------------------------------------- */

void lb_bus_drop_next(lb_bus_t *bus, unsigned slot_mask, unsigned count)
{
   if (!bus) return;
   bus->drop_mask |= slot_mask;
   bus->drop_count = count;
}

int lb_bus_hold(lb_bus_t *bus, unsigned slot, int hold)
{
   if (!bus || slot >= LB_MAX_ENDPOINTS)
      return -1;
   if (hold)
      bus->hold_mask |= (1 << slot);
   else
      bus->hold_mask &= ~(1 << slot);
   return 0;
}

void lb_bus_release(lb_bus_t *bus)
{
   if (!bus)
      return;
   /* deliver held packets FIFO to their recorded destinations */
   lb_pkt_t *p = bus->held_head;
   while (p)
   {
      lb_pkt_t *n = p->next;
      deliver_to_addr(bus, &p->dst, &p->src, p->data, p->len);
      free(p);
      p = n;
   }
   bus->held_head = bus->held_tail = NULL;
}

void lb_bus_inject(lb_bus_t *bus, const np_addr_t *src, const np_addr_t *dst,
                   const uint8_t *data, size_t len)
{
   if (!bus || !src || !dst || !data)
      return;
   deliver_to_addr(bus, dst, src, data, len);
}

unsigned lb_bus_sent_count(lb_bus_t *bus, unsigned slot)
{
   return (bus && slot < LB_MAX_ENDPOINTS) ? bus->sent[slot] : 0;
}

unsigned lb_bus_dropped_count(lb_bus_t *bus)
{
   return bus ? bus->dropped : 0;
}
