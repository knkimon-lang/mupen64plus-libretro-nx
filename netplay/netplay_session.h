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
 * Synchronization model (bounded-delay lockstep, v2):
 *
 *  - All devices agree on a global netplay frame number (u32 sequence that
 *    may wrap; ALL comparisons use NP_FRAME_* sequence-safe macros).
 *    Frame 0 (or cfg.start_frame) begins when the host broadcasts START
 *    after a join grace period; clients enter at the host-provided offset.
 *
 *  - LOCAL INPUT PORT is separate from the NETPLAY SLOT: each device
 *    captures its frontend controller from cfg.local_input_port (default 0,
 *    e.g. the Android touchscreen port) and transmits it under its assigned
 *    remote slot. The game side still sees N64 controller ports == slots.
 *
 *  - At the start of executing frame T a device:
 *      1. captures local input (capture callback), tags it T + D
 *         (D = delay_frames), stores it in its local ring and queues
 *         INPUT(T+D) (+ one repeat of the previous tag for loss resilience);
 *      2. resolves the immutable served state for EVERY slot at frame T:
 *         a. neutralization directive (DEGRADE) for (slot,T) wins;
 *         b. buffered INPUT(slot,T) is served;
 *         c. otherwise a bounded wait: if the peer has not produced the tag
 *            yet (peer is behind/slow) the wait is productive and may last
 *            up to cfg.max_stall_us (frame pacing for mixed-speed devices,
 *            e.g. a 30 FPS client next to a 60 FPS host); if the peer HAS
 *            produced it (packet lost) only a short grace applies;
 *         d. on timeout the slot is served NEUTRAL (all-zero BUTTONS), a
 *            DEGRADE(slot,T) notice is emitted so every device applies the
 *            same neutralization (deterministic, symmetric degradation),
 *            and degradation counters increase.
 *      3. INPUT packets are never applied to a different frame: frame
 *         windows are validated and stale/replayed packets (old session,
 *         old per-slot connection generation) are dropped.
 *
 *  - DEGRADE also protects the target: when a device is told "your slot was
 *    neutralized at frame T", it neutralizes its OWN port at T too, so its
 *    emulation history matches the others. A DEGRADE arriving for an
 *    already-executed frame where real input was served means histories
 *    diverged: the session then transitions to NP_STATE_DESYNCED and STOPPS
 *    serving inputs (explicit, never silent). Host loss escalates to
 *    DESYNCED after cfg.host_lost_desync_us.
 *
 *  - Slow/stalled peers: the host paces itself by waiting (bounded) for peer
 *    progress; consecutive loss beyond the grace degrades symmetrically;
 *    recovery happens via rejoin (v1 has no NACK/retransmission beyond the
 *    single-tag repeat).
 *
 *  Rollback was evaluated and rejected: retro_serialize_size is ~16.8 MB
 *  per state, infeasible at 60 fps on Android.
 *
 * Threading: single-threaded by design (no network worker threads). All
 * calls come from the frontend/emulation thread. The session takes ownership
 * of the transport and destroys it on np_session_destroy().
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
   NP_STATE_DESYNCED,        /* synchronization lost: serving STOPPED (explicit) */
   NP_STATE_FAILED,          /* rejected / fatal */
   NP_STATE_CLOSED           /* torn down */
} np_state_t;

typedef struct {
   np_role_t  role;
   uint16_t   port;             /* host: bind port; client: host port */
   np_addr_t  host_addr;        /* client: host address (manual IP) */
   int        have_host_addr;   /* client: manual address provided */
   int        use_discovery;    /* client: auto-join via multicast ANNOUNCE */
   int        delay_frames;     /* D, clamped to [NP_MIN..NP_MAX] */
   int64_t    max_stall_us;     /* bounded productive wait for slow peers
                                 * (default 100 ms; clamped 1 ms .. 2 s) */
   int64_t    grace_us;         /* host: join grace before START */
   int        local_input_port; /* frontend port captured for OUR input
                                 * (0-3, default 0). Separate from the slot. */
   uint32_t   start_frame;      /* first netplay frame (host base; tests use
                                 * values near 2^32 to exercise wraparound) */
   int64_t    host_lost_desync_us; /* client: escalate to DESYNCED after this
                                    * much host unreachability (default 5 s) */
   np_compat_t compat;          /* my ROM/core identity */
   char       player_name[NP_NAME_SIZE + 1];
   np_transport_t *transport;   /* session takes ownership */
   /* Local input capture: reads the frontend state for `port` (0-3) into
    * *buttons (full BUTTONS union value). Provided by the libretro glue.
    * When NULL, local input is not captured (own port serves NEUTRAL after
    * the startup window) - unit tests may inject via
    * np_session_submit_local_input() instead. */
   void     (*capture_fn)(void *ctx, int port, uint32_t *buttons);
   void      *capture_ctx;
   void     (*log)(void *ctx, const char *fmt, ...);
   void      *log_ctx;
} np_session_config_t;

typedef struct {
   np_state_t state;
   int        local_slot;
   int        local_input_port;
   uint32_t   session_id;
   uint32_t   np_frame;          /* frame about to be executed (RUNNING) */
   uint32_t   rtt_us;            /* latest RTT to host (0 = unknown) */
   uint32_t   jitter_us;         /* smoothed jitter estimate */
   uint64_t   degraded_frames;   /* frames that used neutral fallback (remote) */
   uint64_t   neutral_frames;    /* neutral inputs served (incl. startup/directives) */
   uint64_t   self_neutral_frames; /* own port neutralized by directive */
   uint64_t   late_degrade_events;  /* DEGRADE for an already-executed frame */
   uint64_t   desync_flags;      /* divergence indicators counted */
   uint8_t    players_connected; /* bitmask of connected slots */
   uint32_t   peer_last_input_frame[NP_MAX_PLAYERS];
   uint32_t   peer_progress_frame[NP_MAX_PLAYERS]; /* peer's estimated executed frame */
   int32_t    peer_lag[NP_MAX_PLAYERS];            /* np_frame - progress */
   uint8_t    slot_generation[NP_MAX_PLAYERS];
   int        host_reachable;
   int        desynced;          /* state == NP_STATE_DESYNCED */
   uint8_t    last_reject_reason;
} np_stats_t;

typedef struct np_session np_session_t;

/* Create/destroy. Returns NULL on invalid config (missing transport, bad
 * role, out-of-range ports/local_input_port, ...). The session destroys the
 * transport itself. */
np_session_t *np_session_create(const np_session_config_t *cfg);
void          np_session_destroy(np_session_t *s);

/* Lifecycle */
int np_session_host_start(np_session_t *s);   /* 0 ok, -1 error */
int np_session_client_join(np_session_t *s);  /* 0 ok, -1 error */
void np_session_close(np_session_t *s, uint8_t reason); /* graceful leave */

/* Per-frame stepping (call order per emulation frame):
 *   begin_frame(now) -> emulate frame -> end_frame(now)
 * begin_frame captures the local input (capture_fn), resolves every slot's
 * immutable served state for the frame (bounded waits included) and queues
 * our outgoing input. end_frame flushes network I/O, runs keepalives/
 * SYNC/DEGRADE housekeeping, updates stats and advances the frame.
 * Both are cheap no-ops while the session is not RUNNING. */
void np_session_begin_frame(np_session_t *s, int64_t now_us);
void np_session_end_frame(np_session_t *s, int64_t now_us);

/* Manual input injection (unit tests / headless use). Only meaningful when
 * capture_fn is NULL or as an explicit override for the current frame. */
void np_session_submit_local_input(np_session_t *s, uint32_t buttons);

/* Input serving for the controller path (input plugin glue).
 * Returns true when netplay governs `port` (0-3 == slot) for the frame
 * currently being served; *buttons then holds the immutable per-frame state
 * (possibly NEUTRAL). Returns false when local input must be read normally
 * (no session, not RUNNING, or DESYNCED - serving stopped explicitly). */
bool np_session_serve_input(np_session_t *s, int port, uint32_t *buttons);

/* True when `port` is governed by netplay AND belongs to a REMOTE player
 * (used to suppress cross-device rumble: a remote player's rumble must not
 * fire on this device). */
bool np_session_is_remote_port(np_session_t *s, int port);

/* Introspection */
np_state_t np_session_state(np_session_t *s);
int        np_session_local_slot(np_session_t *s);
int        np_session_local_input_port(np_session_t *s);
bool       np_session_governs_port(np_session_t *s, int port);
void       np_session_get_stats(np_session_t *s, np_stats_t *out);
void       np_session_status_string(np_session_t *s, char *buf, int bufcap);
const char *np_state_name(np_state_t st);

#ifdef __cplusplus
}
#endif

#endif /* NETPLAY_SESSION_H */
