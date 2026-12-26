/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64Plus-Next - netplay_session.h                                   *
 *   Local netplay session: host/client state machine, frame-indexed input   *
 *   synchronization with a bounded-delay lockstep model.                    *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

/*
 * Synchronization model (bounded-delay lockstep, v1):
 *
 *  - All devices agree on a global netplay frame number. Frame 0 begins when
 *    the host broadcasts START (after a join grace period); clients enter at
 *    the offset carried by START (late joiners skip ahead, host and client
 *    both apply a symmetric "neutral input" rule for the first D frames of a
 *    slot's participation, which keeps divergence-free behavior deterministic).
 *
 *  - At the start of executing netplay frame T a device:
 *      1. captures its own physical controller state ( BUTTONS union, 32 bit )
 *         and tags it T + D (D = delay_frames), storing it in its local ring
 *         and queueing an INPUT packet for the peers;
 *      2. ensures every connected remote slot has INPUT for frame T buffered
 *         (bounded wait: NP wait_budget_us, non-blocking polls only);
 *      3. serves, for the whole frame, one immutable per-slot state: its own
 *         delayed snapshot or the peers' buffered inputs; missing input after
 *         the bounded wait degrades to NEUTRAL (all-zero BUTTONS) and is
 *         counted/reported - late packets are never applied to a different
 *         frame.
 *  - After the frame executes, queued INPUTs are flushed, the network is
 *    drained, the host relays client inputs to the other clients, keepalives
 *    (PING/PONG -> RTT/jitter) and periodic host SYNC (frame + per-slot
 *    connectivity) run, and the frame counter advances.
 *
 *  Rollback was evaluated and rejected for v1: retro_serialize_size is
 *  ~16.8 MB per state, so per-frame checkpoint/restore is infeasible at 60 fps
 *  on Android. The bounded-delay model trades D frames (~50 ms at D=3) of
 *  input latency for strict frame ownership and no blocking threads.
 *
 * Threading: single-threaded. All calls come from the frontend/emulation
 * thread (coroutine mode). The session takes ownership of the transport and
 * destroys it on np_session_destroy().
 */

#ifndef NETPLAY_SESSION_H
#define NETPLAY_SESSION_H

#include <stdint.h>
#include <stdbool.h>
#include "netplay_proto.h"
#include "netplay_transport.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
   NP_ROLE_NONE = 0,
   NP_ROLE_HOST,
   NP_ROLE_CLIENT
} np_role_t;

typedef enum {
   NP_STATE_IDLE = 0,        /* not started */
   NP_STATE_HOSTING,         /* host: accepting joins, grace period running */
   NP_STATE_JOINING,         /* client: HELLO sent / discovery listening */
   NP_STATE_WAITING_START,   /* client: welcomed, waiting for START */
   NP_STATE_RUNNING,         /* lockstep active */
   NP_STATE_FAILED,          /* rejected / host gone / fatal */
   NP_STATE_CLOSED           /* torn down */
} np_state_t;

typedef struct {
   np_role_t  role;
   uint16_t   port;             /* host: bind port; client: host port */
   np_addr_t  host_addr;        /* client: host address (manual IP) */
   int        have_host_addr;   /* client: manual address provided */
   int        use_discovery;    /* client: auto-join via multicast ANNOUNCE */
   int        delay_frames;     /* D, clamped to [NP_MIN..NP_MAX] */
   int64_t    wait_budget_us;   /* bounded per-frame wait for missing input */
   int64_t    grace_us;         /* host: join grace before START */
   np_compat_t compat;          /* my ROM/core identity */
   char       player_name[NP_NAME_SIZE + 1];
   np_transport_t *transport;   /* session takes ownership */
   void     (*log)(void *ctx, const char *fmt, ...);
   void      *log_ctx;
} np_session_config_t;

typedef struct {
   np_state_t state;
   int        local_slot;
   uint32_t   session_id;
   uint32_t   np_frame;          /* current/next netplay frame */
   uint32_t   rtt_us;            /* latest RTT to host (0 = unknown) */
   uint32_t   jitter_us;         /* smoothed jitter estimate */
   uint64_t   degraded_frames;   /* frames that used neutral fallback */
   uint64_t   neutral_frames;    /* neutral inputs served (incl. startup) */
   uint8_t    players_connected; /* bitmask of connected slots */
   uint32_t   peer_last_input_frame[NP_MAX_PLAYERS];
   int32_t    peer_lag[NP_MAX_PLAYERS];   /* np_frame - last input frame */
   int        host_reachable;
   uint8_t    last_reject_reason;
} np_stats_t;

typedef struct np_session np_session_t;

/* Create/destroy. create() does not open sockets by itself when a transport
 * is supplied; np_session_host_start()/np_session_client_join() begin the
 * network handshake. Returns NULL on invalid config (allocation failure or
 * missing transport). */
np_session_t *np_session_create(const np_session_config_t *cfg);
void          np_session_destroy(np_session_t *s);

/* Lifecycle */
int np_session_host_start(np_session_t *s);   /* 0 ok, -1 error */
int np_session_client_join(np_session_t *s);  /* 0 ok, -1 error */
void np_session_close(np_session_t *s, uint8_t reason); /* graceful leave */

/* Per-frame stepping (call order per emulation frame):
 *   begin_frame(now) -> [glue captures local input -> submit_local_input]
 *   -> emulate frame -> end_frame(now)
 * All are cheap no-ops while the session is not RUNNING. */
void np_session_begin_frame(np_session_t *s, int64_t now_us);
void np_session_submit_local_input(np_session_t *s, uint32_t buttons);
void np_session_end_frame(np_session_t *s, int64_t now_us);

/* Input serving for the controller path (input plugin glue).
 * Returns true when netplay governs `port` (0-3) for the frame currently
 * being served; *buttons then holds the immutable per-frame state (possibly
 * NEUTRAL). Returns false when netplay is inactive for that port. */
bool np_session_serve_input(np_session_t *s, int port, uint32_t *buttons);

/* Introspection */
np_state_t np_session_state(np_session_t *s);
int        np_session_local_slot(np_session_t *s);
bool       np_session_governs_port(np_session_t *s, int port);
void       np_session_get_stats(np_session_t *s, np_stats_t *out);
void       np_session_status_string(np_session_t *s, char *buf, int bufcap);
const char *np_state_name(np_state_t st);

#ifdef __cplusplus
}
#endif

#endif /* NETPLAY_SESSION_H */