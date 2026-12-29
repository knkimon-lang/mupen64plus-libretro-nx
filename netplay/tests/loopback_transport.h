/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64Plus-Next - tests/loopback_transport.h                         *
 *   In-memory bus transport for deterministic netplay session testing.     *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

/*
 * Models a LAN broadcast domain: every send lands on a central bus; each
 * transport receives only the datagrams addressed to it (plus multicast
 * group traffic when it "joined"). Tests control loss and reordering
 * deterministically:
 *
 *   lb_bus_drop_next(bus, dir_mask, count)  - drop the next N packets
 *   lb_bus_hold(bus, index)                 - hold one packet for reordering
 *   lb_bus_release(bus)                     - release held packets (FIFO)
 *   lb_bus_inject(bus, dst_addr, pkt, len)  - inject a raw datagram
 *
 * No real sockets, no real time dependencies beyond np_monotonic_us().
 */

#ifndef LOOPBACK_TRANSPORT_H
#define LOOPBACK_TRANSPORT_H

#include "netplay_transport.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LB_MAX_ENDPOINTS 6
#define LB_MAX_HELD      32

typedef struct lb_bus lb_bus_t;

/* Create a bus. Endpoints are added with lb_endpoint_create(). */
lb_bus_t *lb_bus_create(void);
void lb_bus_destroy(lb_bus_t *bus);

/* Create a transport endpoint bound to `addr`. The bus owns the transport
 * memory; np_transport_destroy() on it is a no-op that returns it to the bus. */
np_transport_t *lb_endpoint_create(lb_bus_t *bus, np_addr_t addr,
                                   int multicast_joined);

/* Loss control: drop the next `count` packets sent by endpoints matching
 * `slot_mask` (bit i = endpoint i). */
void lb_bus_drop_next(lb_bus_t *bus, unsigned slot_mask, unsigned count);

/* Hold control: packets sent by endpoint `slot` are held (not delivered)
 * until lb_bus_release(). Returns 0 on success. */
int lb_bus_hold(lb_bus_t *bus, unsigned slot, int hold);
void lb_bus_release(lb_bus_t *bus);

/* Inject a raw datagram as if it came from `src` addressed to `dst`. */
void lb_bus_inject(lb_bus_t *bus, const np_addr_t *src, const np_addr_t *dst,
                   const uint8_t *data, size_t len);

/* Stats for assertions. */
unsigned lb_bus_sent_count(lb_bus_t *bus, unsigned slot);
unsigned lb_bus_dropped_count(lb_bus_t *bus);

/* Convenience addresses used by the tests (values only need to be unique
 * and consistent; the loopback compares them for equality). */
#define LB_ADDR_HOST ((np_addr_t){0x0A000001u, 29876}) /* 10.0.0.1:29876 */
#define LB_ADDR_C1   ((np_addr_t){0x0A000002u, 29877}) /* 10.0.0.2:29877 */
#define LB_ADDR_C2   ((np_addr_t){0x0A000003u, 29878}) /* 10.0.0.3:29878 */
#define LB_ADDR_C3   ((np_addr_t){0x0A000004u, 29879}) /* 10.0.0.4:29879 */

#ifdef __cplusplus
}
#endif

#endif /* LOOPBACK_TRANSPORT_H */
