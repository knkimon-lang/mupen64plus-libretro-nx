/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64Plus-Next - netplay_session.c                                   *
 *   Local netplay session state machine + bounded-delay input sync (v2).    *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include "netplay_session.h"

/* --- tuning ----------------------------------------------------------
 * All tunables are #ifndef-guarded so unit tests can compile with short
 * timeouts (e.g. -DNP_PEER_TIMEOUT_US=20000) without touching production
 * defaults. */

#define NP_POLL_MAX_PACKETS      64     /* bounded packets processed per poll */
/* Must satisfy the transport recv contract (netplay_transport.h); the
 * static assert below enforces it at compile time (audit F8). */
#define NP_RECV_BUF              2048
_Static_assert(NP_RECV_BUF >= NP_TRANSPORT_MIN_RECV_BUF,
               "NP_RECV_BUF must be >= NP_TRANSPORT_MIN_RECV_BUF");
/* Audit F7: a persistent receive error (e.g. a dead socket) must not be
 * silently treated as "queue empty"; after this many CONSECUTIVE failures
 * the session escalates to an explicit DESYNCED state. Any healthy poll
 * (empty queue or delivered packet) resets the streak, so transient hiccups
 * never escalate. */
#define NP_RECV_ERROR_LIMIT      64
#ifndef NP_KEEPALIVE_INTERVAL_US
#define NP_KEEPALIVE_INTERVAL_US 1000000LL
#endif
#ifndef NP_SYNC_INTERVAL_US
#define NP_SYNC_INTERVAL_US      500000LL
#endif
#ifndef NP_ANNOUNCE_INTERVAL_US
#define NP_ANNOUNCE_INTERVAL_US  1000000LL
#endif
#ifndef NP_PEER_TIMEOUT_US
#define NP_PEER_TIMEOUT_US       10000000LL
#endif
#ifndef NP_JOIN_TIMEOUT_US
#define NP_JOIN_TIMEOUT_US       15000000LL
#endif
#ifndef NP_WAIT_START_TIMEOUT_US
#define NP_WAIT_START_TIMEOUT_US 30000000LL
#endif
#define NP_WAIT_SLEEP_STEP_US    250
/* Short grace when a peer HAS produced the input (packet lost/in flight):
 * covers reordering + latency without stalling a frame for long. */
#define NP_LOST_GRACE_US         8000
/* Frame divergence bound (frames) before flagging desync suspects. */
#define NP_DIVERGENCE_BOUND      16
#ifndef NP_DEGRADED_LOG_INTERVAL
#define NP_DEGRADED_LOG_INTERVAL 60     /* frames between degraded logs */
#endif

#ifndef NP_DEFAULT_MAX_STALL_US
#define NP_DEFAULT_MAX_STALL_US  100000   /* 100 ms: paces 60fps hosts to
                                           * 30fps clients (1 client frame
                                           * period = 33 ms, x2 margin). */
#endif
#ifndef NP_DEFAULT_GRACE_US
#define NP_DEFAULT_GRACE_US      3000000  /* 3 s join grace */
#endif
#ifndef NP_DEFAULT_HOST_LOST_DESYNC_US
#define NP_DEFAULT_HOST_LOST_DESYNC_US 5000000LL /* 5 s */
#endif
#ifndef NP_DEFAULT_DELAY_FRAMES
#define NP_DEFAULT_DELAY_FRAMES  3
#endif

/* --- input ring (bounded, hole-tolerant, frame-indexed, wrap-safe) ------ */

typedef struct {
   int      valid;
   uint32_t frame;
   uint32_t buttons;
} np_ring_entry_t;

typedef struct {
   uint32_t base;   /* oldest frame the ring can represent (sequence number) */
   uint32_t count;  /* filled span from base (holes have valid=0), <= window */
   np_ring_entry_t entries[NP_FRAME_WINDOW];
} np_ring_t;

/* Invariant: count <= NP_FRAME_WINDOW and entry index == (frame - base)
 * computed as an unsigned sequence distance, so wraparound at 2^32 is safe
 * as long as the distance stays below the window (guaranteed by the insert
 * rejection rules below). */
static void ring_reset(np_ring_t *r)
{
   r->base = 0;
   r->count = 0;
   memset(r->entries, 0, sizeof(r->entries));
}

static void ring_insert(np_ring_t *r, uint32_t frame, uint32_t buttons)
{
   if (r->count == 0)
   {
      r->base = frame;
      r->count = 1;
   }
   else if (NP_FRAME_LT(frame, r->base))
   {
      return; /* stale (sequence-safe) */
   }

   uint32_t off = frame - r->base; /* unsigned distance; valid: < 2^32 */
   if ((int32_t)off < 0 || off >= NP_FRAME_WINDOW)
   {
      /* Distance >= window: slide (drop the oldest frames) or reset when
       * the gap exceeds the whole window (old data is irrelevant). */
      uint32_t shift = off - (NP_FRAME_WINDOW - 1);
      if (shift >= r->count)
      {
         memset(r->entries, 0, sizeof(r->entries));
         r->base = frame;
         r->count = 0;
         off = 0;
      }
      else
      {
         for (uint32_t i = 0; i + shift < r->count; ++i)
            r->entries[i] = r->entries[i + shift];
         r->base += shift;
         r->count -= shift;
         off = frame - r->base; /* == NP_FRAME_WINDOW - 1 */
      }
   }
   if (off >= r->count)
      r->count = off + 1;

   np_ring_entry_t *e = &r->entries[off];
   e->valid = 1;
   e->frame = frame;
   e->buttons = buttons;
}

static int ring_lookup(const np_ring_t *r, uint32_t frame, uint32_t *buttons)
{
   if (r->count == 0 || NP_FRAME_LT(frame, r->base))
      return 0;
   uint32_t off = frame - r->base;
   if (off >= r->count || (int32_t)off < 0)
      return 0;
   const np_ring_entry_t *e = &r->entries[off];
   if (!e->valid || e->frame != frame)
      return 0;
   if (buttons)
      *buttons = e->buttons;
   return 1;
}

/* --- peers ------------------------------------------------------------- */

typedef struct {
   np_addr_t addr;
   int       has_addr;
   int       connected;         /* handshake complete */
   int       ever_joined;
   uint8_t   generation;        /* current connection generation for this slot */
   uint32_t  joined_at_frame;   /* np_frame at welcome (host) / first
                                 * SYNC observation of a connected peer (client) */
   uint32_t  exec_frame;        /* peer's estimated executed frame (max tag-D / ping frame) */
   int64_t   last_seen_us;
   uint32_t  last_input_frame;  /* highest INPUT tag received from this slot */
} np_peer_t;

/* Neutralization history: recent (slot, frame) pairs this device served as
 * NEUTRAL. Used to decide whether a late DEGRADE notice is consistent
 * (we already neutralized) or indicates diverged histories. */
typedef struct {
   uint8_t  slot;
   uint32_t frame;
} np_neutral_event_t;

#define NP_NEUTRAL_HISTORY 16

/* --- session ------------------------------------------------------------ */

struct np_session {
   np_session_config_t cfg;
   np_transport_t *transport;   /* owned */

   np_state_t state;
   uint32_t   session_id;
   int        local_slot;
   uint32_t   np_frame;         /* frame to be executed next (RUNNING) */
   uint32_t   join_offset;      /* netplay frame at which WE entered lockstep */
   uint8_t    my_generation;    /* generation of my own slot */

   /* per-frame served input (immutable during the frame) */
   uint32_t   served_frame;
   uint32_t   served[NP_MAX_PLAYERS];

   /* neutralization directives: bit k of neutral_mask[slot] applies to
    * frame (neutral_base + k). Directives win over ring data. */
   uint64_t   neutral_mask[NP_MAX_PLAYERS];
   uint32_t   neutral_base;
   np_neutral_event_t neutral_hist[NP_NEUTRAL_HISTORY];
   unsigned   neutral_hist_head;

   np_ring_t  rings[NP_MAX_PLAYERS]; /* remote (and self-delayed) inputs */
   np_peer_t  peers[NP_MAX_PLAYERS];

   /* outgoing input queue (captured at frame start, flushed at frame end).
    * The previous tag is re-sent once for loss resilience on hotspots. */
   int        queued_valid;
   uint32_t   queued_frame;
   uint32_t   queued_buttons;
   int        queued_has_prev;
   uint32_t   queued_prev_frame;
   uint32_t   queued_prev_buttons;

   /* timing */
   int64_t    start_time_us;    /* host_start / client_join */
   int64_t    running_since_us;
   int64_t    last_announce_us;
   int64_t    last_ping_us;
   int64_t    last_sync_us;
   int64_t    last_hello_us;
   int64_t    ping_send_us;
   int        ping_pending;
   int64_t    host_lost_since_us; /* 0 = host reachable */
   int        divergence_log_gate;

   /* discovery */
   int        discovery_pending;
   np_addr_t  discovery_addr;

   /* stats */
   uint32_t   rtt_us;
   uint32_t   jitter_ema_x16;
   uint64_t   degraded_frames;
   uint64_t   neutral_frames;
   uint64_t   self_neutral_frames;
   uint64_t   late_degrade_events;
   uint64_t   desync_flags;
   uint8_t    last_reject_reason;
   int        host_reachable;
   int        desynced;
   uint64_t   frames_since_degraded_log;
   uint32_t   recv_error_streak;  /* audit F7: consecutive recv failures */
};

/* --- logging ------------------------------------------------------------ */

static void np_log(np_session_t *s, const char *fmt, ...)
{
   if (!s || !s->cfg.log)
      return;
   char buf[512];
   va_list ap;
   va_start(ap, fmt);
   vsnprintf(buf, sizeof(buf), fmt, ap);
   va_end(ap);
   s->cfg.log(s->cfg.log_ctx, "%s", buf);
}

/* --- helpers ------------------------------------------------------------- */

static int clamp_delay(int d)
{
   if (d < NP_MIN_DELAY_FRAMES) return NP_MIN_DELAY_FRAMES;
   if (d > NP_MAX_DELAY_FRAMES) return NP_MAX_DELAY_FRAMES;
   return d;
}

static np_peer_t *peer_by_slot(np_session_t *s, int slot)
{
   if (slot < 0 || slot >= NP_MAX_PLAYERS)
      return NULL;
   return &s->peers[slot];
}

static np_peer_t *peer_by_addr(np_session_t *s, const np_addr_t *a)
{
   for (int i = 0; i < NP_MAX_PLAYERS; ++i)
      if (s->peers[i].has_addr &&
          s->peers[i].addr.addr_be == a->addr_be &&
          s->peers[i].addr.port == a->port)
         return &s->peers[i];
   return NULL;
}

static bool send_packet(np_session_t *s, const np_packet_t *pkt, const np_addr_t *dst)
{
   uint8_t buf[NP_MAX_PACKET];
   size_t len = 0;
   if (!np_packet_encode(pkt, buf, sizeof(buf), &len))
      return false;
   return np_send(s->transport, buf, len, dst) == (int)len;
}

/* Frame window for incoming INPUT: [np_frame - 8, np_frame + WINDOW],
 * sequence-safe (wraparound at 2^32). */
static bool frame_in_window(np_session_t *s, uint32_t frame)
{
   uint32_t lo = s->np_frame - 8; /* unsigned sequence arithmetic */
   return NP_FRAME_GE(frame, lo) &&
          NP_FRAME_LE(frame, s->np_frame + NP_FRAME_WINDOW);
}

/* --- neutralization directives ------------------------------------------- */

static void np_record_neutral(np_session_t *s, int slot, uint32_t frame)
{
   s->neutral_hist[s->neutral_hist_head].slot = (uint8_t)slot;
   s->neutral_hist[s->neutral_hist_head].frame = frame;
   s->neutral_hist_head = (s->neutral_hist_head + 1) % NP_NEUTRAL_HISTORY;
}

static int np_was_neutralized(np_session_t *s, int slot, uint32_t frame)
{
   for (unsigned i = 0; i < NP_NEUTRAL_HISTORY; ++i)
      if (s->neutral_hist[i].slot == (uint8_t)slot &&
          s->neutral_hist[i].frame == frame)
         return 1;
   return 0;
}

static void np_set_neutral(np_session_t *s, int slot, uint32_t frame)
{
   if (slot < 0 || slot >= NP_MAX_PLAYERS)
      return;
   int32_t diff = NP_FRAME_DIFF(frame, s->neutral_base);
   if (diff < 0 || diff >= NP_FRAME_WINDOW)
      return; /* outside the directive window: late/absurd, handled elsewhere */
   s->neutral_mask[slot] |= (uint64_t)1 << diff;
   np_record_neutral(s, slot, frame);
}

static int np_is_neutral_directed(np_session_t *s, int slot, uint32_t frame)
{
   if (slot < 0 || slot >= NP_MAX_PLAYERS)
      return 0;
   int32_t diff = NP_FRAME_DIFF(frame, s->neutral_base);
   if (diff < 0 || diff >= NP_FRAME_WINDOW)
      return 0;
   return (int)((s->neutral_mask[slot] >> diff) & 1u);
}

/* Advance the directive window when the frame counter moves. */
static void np_advance_neutral_base(np_session_t *s)
{
   int32_t d = NP_FRAME_DIFF(s->np_frame, s->neutral_base);
   if (d >= NP_FRAME_WINDOW)
   {
      memset(s->neutral_mask, 0, sizeof(s->neutral_mask));
      s->neutral_base = s->np_frame;
   }
   else if (d > 0)
   {
      for (int i = 0; i < NP_MAX_PLAYERS; ++i)
         s->neutral_mask[i] >>= d;
      s->neutral_base = s->np_frame;
   }
}

/* --- desync escalation ---------------------------------------------------- */

static void np_mark_desynced(np_session_t *s, const char *why)
{
   if (s->state == NP_STATE_DESYNCED || s->state == NP_STATE_CLOSED ||
       s->state == NP_STATE_FAILED)
      return;
   s->desynced = 1;
   s->desync_flags++;
   s->state = NP_STATE_DESYNCED;
   np_log(s, "DESYNCHRONIZED (%s): input serving stopped on this device; "
             "reload the content on ALL devices to play together again.\n", why);
}

/* --- DEGRADE emission ------------------------------------------------------ */

/* Notify the session that slot `slot` was neutralized at frame `frame`
 * because its input could not be obtained. Clients send to the host (which
 * relays to everyone); the host sends to all connected clients directly. */
static void np_emit_degrade(np_session_t *s, int slot, uint32_t frame)
{
   np_peer_t *p = peer_by_slot(s, slot);
   uint8_t gen = (p && p->ever_joined) ? p->generation : 0;
   np_packet_t pkt;
   if (!np_pack_degrade(&pkt, s->session_id, (uint8_t)slot, frame, gen))
      return;
   if (s->cfg.role == NP_ROLE_HOST)
   {
      for (int i = 0; i < NP_MAX_PLAYERS; ++i)
         if (s->peers[i].connected && s->peers[i].has_addr)
            send_packet(s, &pkt, &s->peers[i].addr);
   }
   else
   {
      np_peer_t *host = &s->peers[0];
      if (host->connected && host->has_addr)
         send_packet(s, &pkt, &host->addr);
   }
}

/* --- outgoing input --------------------------------------------------------- */

static void np_queue_local_input(np_session_t *s, uint32_t buttons)
{
   if (s->state != NP_STATE_RUNNING || s->local_slot < 0)
      return;
   uint32_t tag = s->np_frame + (uint32_t)s->cfg.delay_frames;

   /* Keep the previous tag for one extra send (loss resilience). */
   if (s->queued_valid)
   {
      s->queued_has_prev = 1;
      s->queued_prev_frame = s->queued_frame;
      s->queued_prev_buttons = s->queued_buttons;
   }
   s->queued_valid = 1;
   s->queued_frame = tag;
   s->queued_buttons = buttons;

   /* Store in our own ring so this device serves the same delayed state for
    * its own port (the delay model applies to everyone equally). */
   ring_insert(&s->rings[s->local_slot], tag, buttons);
}

static void np_flush_queued_input(np_session_t *s)
{
   if (!s->queued_valid)
      return;

   np_packet_t pkt;
   int to_all = (s->cfg.role == NP_ROLE_HOST);

   /* Current tag. */
   if (np_pack_input(&pkt, s->session_id, (uint8_t)s->local_slot,
                     s->queued_frame, s->queued_buttons, s->my_generation, 0))
   {
      if (to_all)
      {
         for (int i = 0; i < NP_MAX_PLAYERS; ++i)
            if (s->peers[i].connected && s->peers[i].has_addr && i != s->local_slot)
               send_packet(s, &pkt, &s->peers[i].addr);
      }
      else
      {
         np_peer_t *host = &s->peers[0];
         if (host->connected && host->has_addr)
            send_packet(s, &pkt, &host->addr);
      }
   }

   /* Repeated previous tag (recovers single-packet loss on lossy hotspots). */
   if (s->queued_has_prev &&
       np_pack_input(&pkt, s->session_id, (uint8_t)s->local_slot,
                     s->queued_prev_frame, s->queued_prev_buttons,
                     s->my_generation, 0))
   {
      if (to_all)
      {
         for (int i = 0; i < NP_MAX_PLAYERS; ++i)
            if (s->peers[i].connected && s->peers[i].has_addr && i != s->local_slot)
               send_packet(s, &pkt, &s->peers[i].addr);
      }
      else
      {
         np_peer_t *host = &s->peers[0];
         if (host->connected && host->has_addr)
            send_packet(s, &pkt, &host->addr);
      }
   }

   s->queued_valid = 0;
   s->queued_has_prev = 0;
}

/* --- host relay --------------------------------------------------------------- */

static void np_relay_input(np_session_t *s, uint8_t from_slot, uint32_t frame,
                           uint32_t buttons, uint8_t generation)
{
   if (s->cfg.role != NP_ROLE_HOST)
      return;
   np_packet_t relay;
   if (!np_pack_input(&relay, s->session_id, from_slot, frame, buttons,
                      generation, NP_INPUT_FLAG_RELAYED))
      return;
   for (int i = 0; i < NP_MAX_PLAYERS; ++i)
   {
      np_peer_t *p = &s->peers[i];
      if (p->connected && p->has_addr && i != (int)from_slot && i != s->local_slot)
         send_packet(s, &relay, &p->addr);
   }
}

/* --- packet dispatch ---------------------------------------------------------- */

static void handle_hello(np_session_t *s, const np_packet_t *pkt,
                         const np_addr_t *src)
{
   if (s->cfg.role != NP_ROLE_HOST)
      return;

   uint8_t md5[16];
   uint32_t build = 0;
   char name[NP_NAME_SIZE + 1];
   if (!np_unpack_hello(pkt, md5, &build, name))
      return;

   np_packet_t rej;

   /* Accepting window: host must be hosting or already running. */
   if (s->state != NP_STATE_HOSTING && s->state != NP_STATE_RUNNING)
   {
      np_pack_reject(&rej, s->session_id, NP_REJECT_NOT_ACCEPTING);
      send_packet(s, &rej, src);
      return;
   }

   /* Compatibility verification (stable identifiers, not titles). */
   if (pkt->version != NP_PROTOCOL_VERSION)
   {
      np_pack_reject(&rej, s->session_id, NP_REJECT_PROTO_MISMATCH);
      send_packet(s, &rej, src);
      return;
   }
   if (memcmp(md5, s->cfg.compat.md5, 16) != 0)
   {
      np_log(s, "rejecting '%s': ROM mismatch", name);
      np_pack_reject(&rej, s->session_id, NP_REJECT_ROM_MISMATCH);
      send_packet(s, &rej, src);
      return;
   }
   if (build != s->cfg.compat.core_build_hash)
   {
      np_log(s, "rejecting '%s': core build mismatch", name);
      np_pack_reject(&rej, s->session_id, NP_REJECT_CORE_MISMATCH);
      send_packet(s, &rej, src);
      return;
   }

   /* Repeated HELLO from an already-welcomed address: resend WELCOME (the
    * client may have missed it). Slot stays, generation stays. */
   np_peer_t *existing = peer_by_addr(s, src);
   int slot;
   np_peer_t *p;
   int is_new_peer = 0;

   if (existing != NULL && existing->ever_joined && existing->connected)
   {
      slot = (int)(existing - s->peers);
      p = existing;
   }
   else
   {
      /* Slot assignment: prefer a free slot (1..3, host owns 0); a slot whose
       * peer disconnected may be RECLAIMED by a new address (stale-address
       * recovery), bumping its generation so old packets are dropped. */
      slot = -1;
      for (int i = 1; i < NP_MAX_PLAYERS; ++i)
         if (!s->peers[i].has_addr || !s->peers[i].connected)
         {
            slot = i;
            break;
         }
      if (slot < 0)
      {
         np_log(s, "rejecting '%s': session full", name);
         np_pack_reject(&rej, s->session_id, NP_REJECT_SESSION_FULL);
         send_packet(s, &rej, src);
         return;
      }
      p = &s->peers[slot];
      is_new_peer = !p->connected;
      p->addr = *src;
      p->has_addr = 1;
      p->connected = 1;
      p->generation = (uint8_t)(p->generation + 1); /* bump: stale packets die */
      p->joined_at_frame = (s->state == NP_STATE_RUNNING) ? s->np_frame : 0;
      p->last_seen_us = np_monotonic_us();
      ring_reset(&s->rings[slot]);
      if (is_new_peer)
      {
         p->ever_joined = 1;
         p->exec_frame = 0;
         p->last_input_frame = 0;
      }
   }

   p->last_seen_us = np_monotonic_us();

   /* Roster: tell the newcomer the full current peer registry (connectivity
    * + generations) so it never has to wait for the first periodic SYNC. */
   uint8_t roster_mask = 0;
   uint8_t roster_gen[NP_MAX_PLAYERS];
   for (int i = 0; i < NP_MAX_PLAYERS; ++i)
   {
      roster_gen[i] = s->peers[i].generation;
      if (s->peers[i].connected)
         roster_mask |= (uint8_t)(1u << i);
   }

   np_packet_t wel;
   if (np_pack_welcome(&wel, s->session_id, (uint8_t)slot,
                       (uint8_t)s->cfg.delay_frames, NP_MAX_PLAYERS,
                       p->generation, roster_mask, roster_gen,
                       s->cfg.compat.md5, s->cfg.compat.core_build_hash))
      send_packet(s, &wel, src);

   /* Late joiner (session already running): send START immediately with the
    * current offset so the client enters lockstep at the right frame. */
   if (s->state == NP_STATE_RUNNING)
   {
      np_packet_t start;
      if (np_pack_start(&start, s->session_id, s->np_frame))
         send_packet(s, &start, src);
   }

   np_log(s, "welcomed '%s' as player %d (slot %d, gen %u)", name, slot + 1,
          slot, (unsigned)p->generation);
}

static void handle_input(np_session_t *s, const np_packet_t *pkt,
                         const np_addr_t *src)
{
   uint8_t slot = 0, gen = 0;
   uint32_t frame = 0, buttons = 0;
   uint8_t flags = 0;
   if (!np_unpack_input(pkt, &slot, &frame, &buttons, &gen, &flags))
      return;

   /* Never trust arbitrary slots/frames/generations. Role-specific trust
    * rules follow (host: direct peer; client: host-sourced only). */
   if (slot >= NP_MAX_PLAYERS || (int)slot == s->local_slot)
      return;
   np_peer_t *p = peer_by_slot(s, slot);
   if (!p)
      return;
   if (!frame_in_window(s, frame))
      return;

   if (s->cfg.role == NP_ROLE_HOST)
   {
      /* Only accept direct INPUT from the owning, connected peer's address
       * with the current generation (stale/replayed packets die). */
      if (!p->connected || !p->has_addr)
         return;
      if (gen != p->generation)
         return;
      if (!(p->addr.addr_be == src->addr_be && p->addr.port == src->port))
         return;
      ring_insert(&s->rings[slot], frame, buttons);
      if (NP_FRAME_GT(frame, p->last_input_frame))
         p->last_input_frame = frame;
      /* Peer executed frame (tag - D): */
      uint32_t exec = frame - (uint32_t)s->cfg.delay_frames;
      if (NP_FRAME_GT(exec, p->exec_frame))
         p->exec_frame = exec;
      p->last_seen_us = np_monotonic_us();
      np_relay_input(s, slot, frame, buttons, gen);
   }
   else
   {
      /* Client (star topology): every INPUT is sourced from the host's
       * address - the host's own input (slot 0) or a relay of another
       * client's input. Validate slot generation (learned via SYNC) and
       * frame window; never trust arbitrary senders. */
      np_peer_t *host = &s->peers[0];
      if (!host->connected || !host->has_addr)
         return;
      if (!(host->addr.addr_be == src->addr_be && host->addr.port == src->port))
         return;
      if (!p->ever_joined || gen != p->generation)
         return; /* stale/replayed or unknown-slot packet */

      if (slot == 0)
      {
         host->last_seen_us = np_monotonic_us();
         s->host_reachable = 1;
         s->host_lost_since_us = 0;
      }
      ring_insert(&s->rings[slot], frame, buttons);
      p->last_seen_us = np_monotonic_us();
      if (NP_FRAME_GT(frame, p->last_input_frame))
         p->last_input_frame = frame;
      uint32_t exec = frame - (uint32_t)s->cfg.delay_frames;
      if (NP_FRAME_GT(exec, p->exec_frame))
         p->exec_frame = exec;
   }
}

static void handle_welcome(np_session_t *s, const np_packet_t *pkt)
{
   if (s->cfg.role != NP_ROLE_CLIENT)
      return;
   if (s->state != NP_STATE_JOINING && s->state != NP_STATE_WAITING_START)
      return;

   uint8_t slot = 0, delay = 0, maxp = 0, gen = 0;
   uint8_t roster_mask = 0;
   uint8_t roster_gen[NP_MAX_PLAYERS];
   uint8_t host_md5[16];
   uint32_t host_build = 0;
   if (!np_unpack_welcome(pkt, &slot, &delay, &maxp, &gen, &roster_mask,
                          roster_gen, host_md5, &host_build))
      return;
   if (pkt->session_id == 0)
      return;

   /* Verify the host identity echo against our own compat info: the host
    * must be running the same ROM/build (rejects spoofed/mismatched hosts). */
   if (memcmp(host_md5, s->cfg.compat.md5, 16) != 0 ||
       host_build != s->cfg.compat.core_build_hash)
   {
      s->state = NP_STATE_FAILED;
      s->last_reject_reason = NP_REJECT_CORE_MISMATCH;
      np_log(s, "host identity mismatch - refusing session");
      return;
   }

   s->session_id = pkt->session_id;
   s->local_slot = slot;
   s->my_generation = gen;
   s->cfg.delay_frames = clamp_delay(delay);

   /* Apply the host-provided peer registry immediately (no SYNC wait). */
   for (int i = 0; i < NP_MAX_PLAYERS; ++i)
   {
      np_peer_t *p = &s->peers[i];
      int conn = (roster_mask >> i) & 1u;
      p->generation = roster_gen[i];
      if (i == 0)
      {
         /* The host is always connected to itself. */
         p->connected = 1;
         p->ever_joined = 1;
         p->generation = 0;
         p->last_seen_us = np_monotonic_us();
      }
      else if (conn)
      {
         if (!p->connected)
            np_log(s, "roster: player %d already connected (gen %u)",
                   i + 1, roster_gen[i]);
         p->connected = 1;
         p->ever_joined = 1;
      }
   }

   s->state = NP_STATE_WAITING_START;
   s->start_time_us = np_monotonic_us(); /* restart join timeout clock */
   np_log(s, "welcomed as player %d (slot %d, gen %u), delay=%d, roster=0x%X; waiting for START",
          slot + 1, slot, gen, s->cfg.delay_frames, roster_mask);
}

static void handle_reject(np_session_t *s, const np_packet_t *pkt)
{
   if (s->cfg.role != NP_ROLE_CLIENT)
      return;
   uint8_t reason = 0;
   if (!np_unpack_reject(pkt, &reason))
      return;
   s->last_reject_reason = reason;
   s->state = NP_STATE_FAILED;
   np_log(s, "join rejected: %s", np_reject_name(reason));
}

static void handle_start(np_session_t *s, const np_packet_t *pkt)
{
   if (s->cfg.role != NP_ROLE_CLIENT)
      return;
   if (s->state == NP_STATE_RUNNING || s->state == NP_STATE_DESYNCED)
      return; /* idempotent re-broadcasts are ignored */
   if (s->state != NP_STATE_WAITING_START)
      return;

   s->np_frame = pkt->frame; /* start offset chosen by the host */
   s->join_offset = pkt->frame;
   s->neutral_base = pkt->frame;
   s->served_frame = s->np_frame;
   s->state = NP_STATE_RUNNING;
   s->running_since_us = np_monotonic_us();
   s->host_reachable = 1;
   s->host_lost_since_us = 0;
   np_log(s, "lockstep started at frame %u", (unsigned)s->np_frame);
}

static void handle_sync(np_session_t *s, const np_packet_t *pkt,
                        const np_addr_t *src)
{
   if (s->cfg.role != NP_ROLE_CLIENT)
      return;

   np_sync_slot_t slots[NP_MAX_PLAYERS];
   uint32_t host_frame = 0;
   if (!np_unpack_sync(pkt, &host_frame, slots))
      return;

   np_peer_t *host = &s->peers[0];
   /* Source binding (audit F1): SYNC is host-originated by the star
    * topology, and nothing else may mutate our roster. The host address is
    * anchored by the first HELLO send (send_packet), i.e. it is always
    * known before a legitimate SYNC can arrive. Without this check any
    * party that learned the session id (sniffable on the LAN) could
    * rewrite peer generations - starving real players' inputs of trusted
    * packets - or force the divergence DESYNC below with a bogus
    * host_frame. Legitimate flows are untouched: the host unicasts SYNC to
    * each connected client, and clients never send SYNC. */
   if (!host->has_addr ||
       host->addr.addr_be != src->addr_be || host->addr.port != src->port)
      return;

   host->last_seen_us = np_monotonic_us();
   host->connected = 1;
   s->host_reachable = 1;
   s->host_lost_since_us = 0;

   for (int i = 0; i < NP_MAX_PLAYERS; ++i)
   {
      np_peer_t *p = &s->peers[i];
      if (i == 0)
         continue;
      if (slots[i].connected && !p->connected)
      {
         p->connected = 1;
         p->ever_joined = 1;
         /* Anchor the late-join neutral window to the frame at which we FIRST
          * see this peer. The host stamps joined_at_frame when it welcomes a
          * player; a running client only learns of a late joiner through the
          * periodic SYNC, and without this anchor joined_at_frame stays 0, so
          * the client's warmup window (T < joined_at_frame + D + 1) collapses
          * to nothing. The client would then enter the bounded-wait path for a
          * peer that has not produced its first input yet, time out, emit a
          * DEGRADE for a frame the host already neutralized via its own
          * (unrecorded) warmup window, and desync on a false "diverged
          * history". Mirroring the host here keeps every device's neutral
          * window aligned during a late join. */
         p->joined_at_frame = s->np_frame;
         np_log(s, "player %d connected (gen %u)", i + 1,
                (unsigned)slots[i].generation);
      }
      else if (!slots[i].connected && p->connected)
      {
         p->connected = 0;
         ring_reset(&s->rings[i]);
         np_log(s, "player %d disconnected", i + 1);
      }
      p->generation = slots[i].generation;
      p->last_input_frame = slots[i].last_input_frame;
      if (NP_FRAME_GT(slots[i].peer_current_frame, p->exec_frame))
         p->exec_frame = slots[i].peer_current_frame;
   }

   /* Frame divergence check: in paced lockstep every device sits at (about)
    * the same frame. A large divergence means synchronization was lost -
    * flag it explicitly instead of silently reporting RUNNING. */
   int32_t divergence = NP_FRAME_DIFF(s->np_frame, host_frame);
   if (divergence < 0) divergence = -divergence;
   if ((uint32_t)divergence > (uint32_t)(NP_DIVERGENCE_BOUND + s->cfg.delay_frames))
   {
      np_log(s, "frame divergence detected (mine=%u host=%u)",
             (unsigned)s->np_frame, (unsigned)host_frame);
      np_mark_desynced(s, "frame divergence vs host");
   }
}

static void handle_disconnect(np_session_t *s, const np_packet_t *pkt,
                              const np_addr_t *src)
{
   uint8_t reason = 0, gen = 0;
   if (!np_unpack_disconnect(pkt, &reason, &gen))
      return;

   if (s->cfg.role == NP_ROLE_CLIENT)
   {
      np_peer_t *host = &s->peers[0];
      if (host->has_addr && host->addr.addr_be == src->addr_be &&
          host->addr.port == src->port)
      {
         host->connected = 0;
         s->host_reachable = 0;
         if (s->host_lost_since_us == 0)
            s->host_lost_since_us = np_monotonic_us();
         np_log(s, "host disconnected (reason %u); remote inputs degrade to "
                   "neutral; session ends if the host does not return",
                reason);
      }
      return;
   }

   /* Host: mark the leaving client (generation-validated). */
   np_peer_t *p = peer_by_addr(s, src);
   if (p && p->connected && gen == p->generation)
   {
      p->connected = 0;
      ring_reset(&s->rings[(int)(p - s->peers)]);
      np_log(s, "player slot %d disconnected (reason %u, gen %u)",
             (int)(p - s->peers) + 1, reason, gen);
   }
}

static void handle_ping_pong(np_session_t *s, const np_packet_t *pkt,
                             const np_addr_t *src, int64_t now_us)
{
   uint32_t echoed = 0;
   if (!np_unpack_ping_frame(pkt, &echoed))
      return;

   np_peer_t *p = peer_by_addr(s, src);

   if (pkt->type == NP_MSG_PING)
   {
      if (p)
      {
         p->last_seen_us = now_us;
         if (NP_FRAME_GT(echoed, p->exec_frame))
            p->exec_frame = echoed; /* PING carries the sender's np_frame */
      }
      if (s->cfg.role == NP_ROLE_HOST)
      {
         np_packet_t pong;
         int slot_for_pong = (p != NULL) ? (int)(p - s->peers) : (int)NP_SLOT_NONE;
         if (np_pack_pong(&pong, s->session_id, (uint8_t)slot_for_pong, echoed))
            send_packet(s, &pong, src);
      }
   }
   else /* PONG */
   {
      np_peer_t *host = &s->peers[0];
      bool from_host = (host->has_addr &&
                        host->addr.addr_be == src->addr_be &&
                        host->addr.port == src->port);
      if (s->ping_pending && s->cfg.role == NP_ROLE_CLIENT && from_host)
      {
         int64_t rtt = now_us - s->ping_send_us;
         if (rtt < 0) rtt = 0;
         int64_t prev = (int64_t)s->rtt_us;
         int64_t diff = rtt - prev;
         if (diff < 0) diff = -diff;
         s->jitter_ema_x16 = (uint32_t)((s->jitter_ema_x16 * 15 +
                                         (uint32_t)diff * 16u) / 16u);
         s->rtt_us = (uint32_t)rtt;
         s->ping_pending = 0;
      }
      if (from_host)
      {
         host->last_seen_us = now_us;
         host->connected = 1;
         s->host_reachable = 1;
         s->host_lost_since_us = 0;
      }
   }
}

static void handle_degrade(np_session_t *s, const np_packet_t *pkt,
                           const np_addr_t *src)
{
   uint8_t slot = 0, gen = 0;
   uint32_t frame = 0;
   if (!np_unpack_degrade(pkt, &slot, &frame, &gen))
      return;
   if (slot >= NP_MAX_PLAYERS)
      return;

   /* Source binding (audit F2): on a client, DEGRADE only ever arrives from
    * the host - either the host's own notices or its relay of peer notices
    * (star topology); on the host, only from registered peer addresses.
    * The generation validation below still handles staleness and slot
    * reuse. Without this check, any party that learned the session id AND
    * a slot generation (both sniffable) could force neutralizations of
    * arbitrary (slot, frame) pairs inside the directive window, or trigger
    * the diverged-history DESYNC below for frames the receiver already
    * served with real input. */
   if (s->cfg.role == NP_ROLE_CLIENT)
   {
      np_peer_t *host = &s->peers[0];
      if (!host->has_addr ||
          host->addr.addr_be != src->addr_be || host->addr.port != src->port)
         return;
   }
   else if (!peer_by_addr(s, src))
   {
      return; /* unregistered sender */
   }

   /* Generation validation: a notice about a slot whose connection has been
    * replaced is stale. The own slot (host: slot 0) has no peer entry, so it
    * is validated against the session's own generation instead. */
   if ((int)slot == s->local_slot)
   {
      if (gen != s->my_generation)
         return;
   }
   else
   {
      np_peer_t *p = peer_by_slot(s, (int)slot);
      if (!p || !p->ever_joined)
         return;
      if (gen != p->generation)
         return;
   }

   if (NP_FRAME_LT(frame, s->np_frame))
   {
      /* Late notice for an already-executed frame. */
      if (np_was_neutralized(s, (int)slot, frame))
      {
         /* Consistent: we already served neutral for it. */
         s->late_degrade_events++;
         return;
      }
      /* We served (or will serve) real input where the notifier used
       * neutral: histories diverged. Be explicit, never silent. */
      s->late_degrade_events++;
      np_log(s, "late DEGRADE for slot %d frame %u: input histories diverged",
             slot + 1, (unsigned)frame);
      np_mark_desynced(s, "late degrade (diverged history)");
      return;
   }

   int32_t ahead = NP_FRAME_DIFF(frame, s->np_frame);
   if (ahead >= NP_FRAME_WINDOW)
      return; /* absurdly far in the future: ignore */

   /* Apply the directive: every device neutralizes this (slot, frame). */
   np_set_neutral(s, (int)slot, frame);
   if ((int)slot == s->local_slot)
      np_log(s, "neutralizing own player input at frame %u (peer-side loss)",
             (unsigned)frame);

   /* Host relays client-originated notices to ALL other clients so every
    * device applies the identical neutralization (star topology). */
   if (s->cfg.role == NP_ROLE_HOST)
   {
      np_packet_t relay;
      if (np_pack_degrade(&relay, s->session_id, slot, frame, gen))
      {
         for (int i = 0; i < NP_MAX_PLAYERS; ++i)
            if (s->peers[i].connected && s->peers[i].has_addr)
               send_packet(s, &relay, &s->peers[i].addr);
      }
   }
}

static void handle_announce(np_session_t *s, const np_packet_t *pkt,
                            const np_addr_t *src)
{
   if (s->cfg.role != NP_ROLE_CLIENT)
      return;
   if (s->state != NP_STATE_JOINING)
      return;
   if (s->cfg.have_host_addr)
      return; /* manual address wins */

   uint8_t md5[16];
   uint32_t build = 0;
   char name[NP_ANNOUNCE_NAME_SIZE + 1];
   uint16_t port = 0;
   uint8_t slots_used = 0, proto = 0;
   if (!np_unpack_announce(pkt, &port, md5, &build, name, &slots_used, &proto))
      return;

   if (proto != NP_PROTOCOL_VERSION)
      return;
   if (memcmp(md5, s->cfg.compat.md5, 16) != 0)
      return;
   if (build != s->cfg.compat.core_build_hash)
      return;

   s->discovery_pending = 1;
   s->discovery_addr.addr_be = src->addr_be;
   s->discovery_addr.port = port;
   np_log(s, "discovery found session '%s' on %u (slots used: %d)",
          name, (unsigned)port, slots_used);
}

/* Drain and process incoming packets. Returns the number processed. */
static int np_session_poll(np_session_t *s, int64_t now_us)
{
   uint8_t buf[NP_RECV_BUF];
   np_addr_t src;
   int processed = 0;

   while (processed < NP_POLL_MAX_PACKETS)
   {
      int64_t recv_us = now_us;
      int n = np_recv(s->transport, buf, sizeof(buf), &src, &recv_us);
      if (n == 0)
      {
         s->recv_error_streak = 0; /* socket healthy; queue empty */
         break;
      }
      if (n < 0)
      {
         /* Audit F7: a persistent transport error (dead/closed socket etc.)
          * must not masquerade as "queue empty" - that would look like an
          * idle-but-healthy session until unrelated timeouts fired. Count
          * consecutive failures and escalate to an explicit, visible
          * DESYNCED state. */
         s->recv_error_streak++;
         if (s->recv_error_streak >= NP_RECV_ERROR_LIMIT)
         {
            np_log(s, "transport receive failed %u times consecutively; "
                      "ending session", (unsigned)NP_RECV_ERROR_LIMIT);
            np_mark_desynced(s, "transport receive error");
         }
         break;
      }
      s->recv_error_streak = 0; /* a packet was delivered: socket healthy */
      processed++;

      np_packet_t pkt;
      if (!np_packet_decode(buf, (size_t)n, &pkt))
         continue; /* malformed: ignore */

      if (recv_us == 0)
         recv_us = np_monotonic_us();

      /* Session identity check (pre-session messages carry session_id=0). */
      bool pre_session = (pkt.type == NP_MSG_HELLO || pkt.type == NP_MSG_ANNOUNCE ||
                          pkt.type == NP_MSG_REJECT);
      if (!pre_session && s->session_id != 0 && pkt.session_id != s->session_id)
         continue;

      switch (pkt.type)
      {
         case NP_MSG_HELLO:      handle_hello(s, &pkt, &src); break;
         case NP_MSG_INPUT:      handle_input(s, &pkt, &src); break;
         case NP_MSG_WELCOME:    handle_welcome(s, &pkt); break;
         case NP_MSG_REJECT:     handle_reject(s, &pkt); break;
         case NP_MSG_START:      handle_start(s, &pkt); break;
         case NP_MSG_SYNC:       handle_sync(s, &pkt, &src); break;
         case NP_MSG_DISCONNECT: handle_disconnect(s, &pkt, &src); break;
         case NP_MSG_PING:
         case NP_MSG_PONG:       handle_ping_pong(s, &pkt, &src, recv_us); break;
         case NP_MSG_ANNOUNCE:   handle_announce(s, &pkt, &src); break;
         case NP_MSG_DEGRADE:    handle_degrade(s, &pkt, &src); break;
         default: break;
      }
   }
   return processed;
}

/* --- per-frame serving resolution ------------------------------------------ */

/*
 * Resolve the immutable served state for one remote slot at frame T.
 * Returns the buttons value; *neutralized tells the caller whether the
 * value is a NEUTRAL fallback (for counters / DEGRADE emission).
 */
static uint32_t resolve_remote_slot(np_session_t *s, int slot, uint32_t T,
                                    int64_t now_us, int *neutralized,
                                    int *emit_degrade)
{
   uint32_t buttons = 0;
   *neutralized = 0;
   *emit_degrade = 0;

   np_peer_t *p = &s->peers[slot];

   /* (a) Neutralization directive wins over everything. */
   if (np_is_neutral_directed(s, slot, T))
   {
      *neutralized = 1;
      s->neutral_frames++;
      if (slot == s->local_slot)
         s->self_neutral_frames++;
      return 0;
   }

   /* (b) Buffered input. */
   if (ring_lookup(&s->rings[slot], T, &buttons))
      return buttons;

   /* (c) No peer expected: neutral without waiting (deterministic). */
   int late_join_window = 0;
   {
      uint32_t join_ref = (p->joined_at_frame > s->join_offset)
                          ? p->joined_at_frame : s->join_offset;
      late_join_window = NP_FRAME_LT(T, join_ref + (uint32_t)s->cfg.delay_frames + 1);
   }
   if (!p->connected || late_join_window)
   {
      *neutralized = 1;
      if (p->ever_joined)
      {
         s->neutral_frames++;
         if (slot == s->local_slot)
            s->self_neutral_frames++;
      }
      return 0;
   }

   /* (d) Bounded wait. Two regimes:
    *   - peer has NOT produced the tag yet (peer behind/slow): productive
    *     wait up to max_stall_us -> frames pace to the slowest peer.
    *   - peer HAS produced it (packet lost / in flight): short grace only. */
   const uint32_t D = (uint32_t)s->cfg.delay_frames;
   uint32_t need_exec = T - D; /* sequence-safe unsigned arithmetic */
   bool produced = NP_FRAME_GE(p->exec_frame, need_exec);

   int64_t budget = produced ? NP_LOST_GRACE_US : s->cfg.max_stall_us;
   int64_t deadline = now_us + budget;

   while (np_monotonic_us() < deadline)
   {
      np_session_poll(s, np_monotonic_us());
      if (s->state != NP_STATE_RUNNING)
         break; /* desync/failed mid-wait: caller re-checks */
      if (np_is_neutral_directed(s, slot, T))
      {
         *neutralized = 1;
         s->neutral_frames++;
         if (slot == s->local_slot)
            s->self_neutral_frames++;
         return 0;
      }
      if (ring_lookup(&s->rings[slot], T, &buttons))
         return buttons;
      np_sleep_us(NP_WAIT_SLEEP_STEP_US);
   }

   if (s->state == NP_STATE_RUNNING &&
       (ring_lookup(&s->rings[slot], T, &buttons) ||
        np_is_neutral_directed(s, slot, T)))
   {
      if (np_is_neutral_directed(s, slot, T))
      {
         *neutralized = 1;
         s->neutral_frames++;
         if (slot == s->local_slot)
            s->self_neutral_frames++;
         return 0;
      }
      return buttons;
   }

   if (s->state != NP_STATE_RUNNING)
   {
      *neutralized = 1;
      return 0;
   }

   /* (e) Timeout: NEUTRAL fallback + directive + DEGRADE notice. */
   *neutralized = 1;
   *emit_degrade = 1;
   s->degraded_frames++;
   s->frames_since_degraded_log++;
   if (s->frames_since_degraded_log >= NP_DEGRADED_LOG_INTERVAL)
   {
      s->frames_since_degraded_log = 0;
      np_log(s, "input for slot %d frame %u missing beyond %lld us (%s); "
                "using NEUTRAL and notifying session",
             slot + 1, (unsigned)T, (long long)budget,
             produced ? "packet lost" : "peer too slow");
   }
   np_set_neutral(s, slot, T);
   return 0;
}

/* --- lifecycle --------------------------------------------------------------- */

int np_session_host_start(np_session_t *s)
{
   if (!s || s->cfg.role != NP_ROLE_HOST || !s->transport)
      return -1;
   if (s->state != NP_STATE_IDLE)
      return -1;

   s->local_slot = 0;
   s->my_generation = 0;
   s->session_id = (uint32_t)(np_monotonic_us() & 0x7FFFFFFFu) | 1u;
   s->state = NP_STATE_HOSTING;
   s->start_time_us = np_monotonic_us();
   s->last_announce_us = 0;

   for (int i = 0; i < NP_MAX_PLAYERS; ++i)
      ring_reset(&s->rings[i]);

   np_log(s, "hosting session %08X on port %u (grace %lld ms, delay %d, "
             "local input port %d, max stall %lld ms)",
          s->session_id, (unsigned)s->cfg.port,
          (long long)(s->cfg.grace_us / 1000), s->cfg.delay_frames,
          s->cfg.local_input_port, (long long)(s->cfg.max_stall_us / 1000));
   return 0;
}

static void np_send_hello(np_session_t *s, const np_addr_t *dst)
{
   np_packet_t hello;
   if (!np_pack_hello(&hello, s->cfg.compat.md5,
                      s->cfg.compat.core_build_hash, s->cfg.player_name))
      return;
   /* Remember the host address: outgoing input and packet validation rely
    * on peers[0] knowing where the host is. */
   if (dst && !s->peers[0].has_addr)
   {
      s->peers[0].addr = *dst;
      s->peers[0].has_addr = 1;
   }
   send_packet(s, &hello, dst);
}

int np_session_client_join(np_session_t *s)
{
   if (!s || s->cfg.role != NP_ROLE_CLIENT || !s->transport)
      return -1;
   if (s->state != NP_STATE_IDLE)
      return -1;
   if (!s->cfg.have_host_addr && !s->cfg.use_discovery)
      return -1;

   s->local_slot = -1;
   s->state = NP_STATE_JOINING;
   s->start_time_us = np_monotonic_us();
   s->last_hello_us = 0;

   for (int i = 0; i < NP_MAX_PLAYERS; ++i)
      ring_reset(&s->rings[i]);

   if (s->cfg.have_host_addr)
   {
      np_send_hello(s, &s->cfg.host_addr);
      s->last_hello_us = np_monotonic_us();
      char addrstr[64];
      np_addr_format(&s->cfg.host_addr, addrstr, sizeof(addrstr));
      np_log(s, "joining host %s ...", addrstr);
   }
   else
   {
      np_log(s, "discovery mode - listening for sessions on " NP_MULTICAST_GROUP ":%d",
             NP_DISCOVERY_PORT);
   }
   return 0;
}

void np_session_close(np_session_t *s, uint8_t reason)
{
   if (!s || s->state == NP_STATE_CLOSED || s->state == NP_STATE_IDLE)
      return;

   if (s->transport && s->session_id != 0)
   {
      np_packet_t disc;
      int my_slot = (s->local_slot >= 0) ? s->local_slot : 0;
      if (np_pack_disconnect(&disc, s->session_id, (uint8_t)my_slot,
                             reason, s->my_generation))
      {
         if (s->cfg.role == NP_ROLE_CLIENT && s->peers[0].has_addr)
            send_packet(s, &disc, &s->peers[0].addr);
         else if (s->cfg.role == NP_ROLE_HOST)
         {
            for (int i = 0; i < NP_MAX_PLAYERS; ++i)
               if (s->peers[i].connected && s->peers[i].has_addr)
                  send_packet(s, &disc, &s->peers[i].addr);
         }
      }
   }
   s->state = NP_STATE_CLOSED;
   np_log(s, "session closed (reason %u)", reason);
}

/* --- per-frame stepping -------------------------------------------------------- */

void np_session_begin_frame(np_session_t *s, int64_t now_us)
{
   if (!s || s->state != NP_STATE_RUNNING)
      return;

   /* Quick drain so freshly arrived inputs/directives are visible. */
   np_session_poll(s, now_us);
   if (s->state != NP_STATE_RUNNING)
      return;

   /* Capture the LOCAL input (from cfg.local_input_port - independent of
    * our netplay slot) and queue it tagged T+D. */
   if (s->cfg.capture_fn)
   {
      uint32_t buttons = 0;
      s->cfg.capture_fn(s->cfg.capture_ctx, s->cfg.local_input_port, &buttons);
      np_queue_local_input(s, buttons);
   }

   const uint32_t T = s->np_frame;
   s->served_frame = T;
   np_advance_neutral_base(s);

   for (int slot = 0; slot < NP_MAX_PLAYERS; ++slot)
   {
      int neutralized = 0, emit_degrade = 0;

      if (slot == s->local_slot)
      {
         /* Own delayed snapshot (captured D frames ago), directives first. */
         if (np_is_neutral_directed(s, slot, T))
         {
            s->served[slot] = 0;
            s->neutral_frames++;
            s->self_neutral_frames++;
            continue;
         }
         if (ring_lookup(&s->rings[slot], T, &s->served[slot]))
            continue;
         /* Startup window: our first tag is (entry_frame + 1 + D), so the
          * first frames have no own snapshot yet - symmetric NEUTRAL. */
         s->served[slot] = 0;
         s->neutral_frames++;
         continue;
      }

      uint32_t buttons = resolve_remote_slot(s, slot, T, now_us,
                                             &neutralized, &emit_degrade);
      s->served[slot] = buttons;
      if (emit_degrade)
         np_emit_degrade(s, slot, T);
   }
}

void np_session_submit_local_input(np_session_t *s, uint32_t buttons)
{
   if (!s)
      return;
   np_queue_local_input(s, buttons);
}

void np_session_end_frame(np_session_t *s, int64_t now_us)
{
   if (!s)
      return;
   if (s->state == NP_STATE_CLOSED || s->state == NP_STATE_IDLE ||
       s->state == NP_STATE_DESYNCED || s->state == NP_STATE_FAILED)
      return; /* terminal until destroy/reload: no I/O, explicit state */

   /* 1. Flush our captured input for the frame that just executed. */
   np_flush_queued_input(s);

   /* 2. Drain + process the network. */
   np_session_poll(s, now_us);

   /* 3. Periodic host/client housekeeping (state-guarded per block:
    *    HOSTING/JOINING/WAITING_START phases MUST keep running their
    *    lifecycle logic here). */
   if (s->cfg.role == NP_ROLE_HOST)
   {
      /* Grace period elapsed? Enter lockstep and tell everyone. */
      if (s->state == NP_STATE_HOSTING &&
          now_us - s->start_time_us >= s->cfg.grace_us)
      {
         s->state = NP_STATE_RUNNING;
         s->np_frame = s->cfg.start_frame;
         s->join_offset = s->cfg.start_frame;
         s->neutral_base = s->cfg.start_frame;
         s->served_frame = s->np_frame;
         s->running_since_us = now_us;
         np_packet_t start;
         if (np_pack_start(&start, s->session_id, s->np_frame))
         {
            for (int i = 0; i < NP_MAX_PLAYERS; ++i)
               if (s->peers[i].connected && s->peers[i].has_addr)
                  send_packet(s, &start, &s->peers[i].addr);
         }
         np_log(s, "lockstep started at frame %u (session %08X)",
                (unsigned)s->np_frame, s->session_id);
      }

      /* Re-broadcast START + SYNC every sync interval: clients that missed
       * START (or joined during grace) can still enter; idempotent. */
      if (s->state == NP_STATE_RUNNING &&
          now_us - s->last_sync_us >= NP_SYNC_INTERVAL_US)
      {
         s->last_sync_us = now_us;
         np_packet_t start;
         if (np_pack_start(&start, s->session_id, s->np_frame))
         {
            for (int i = 0; i < NP_MAX_PLAYERS; ++i)
               if (s->peers[i].connected && s->peers[i].has_addr)
                  send_packet(s, &start, &s->peers[i].addr);
         }
         np_sync_slot_t slots[NP_MAX_PLAYERS];
         for (int i = 0; i < NP_MAX_PLAYERS; ++i)
         {
            slots[i].connected = (uint8_t)(s->peers[i].connected ? 1 : 0);
            slots[i].generation = s->peers[i].generation;
            slots[i].last_input_frame = s->peers[i].last_input_frame;
            slots[i].peer_current_frame = s->peers[i].exec_frame;
         }
         np_packet_t sync;
         if (np_pack_sync(&sync, s->session_id, s->np_frame, slots))
         {
            for (int i = 0; i < NP_MAX_PLAYERS; ++i)
               if (s->peers[i].connected && s->peers[i].has_addr)
                  send_packet(s, &sync, &s->peers[i].addr);
         }
      }

      /* Discovery announcements while hosting. */
      if (s->state == NP_STATE_HOSTING &&
          now_us - s->last_announce_us >= NP_ANNOUNCE_INTERVAL_US)
      {
         s->last_announce_us = now_us;
         uint8_t slots_used = 0;
         for (int i = 0; i < NP_MAX_PLAYERS; ++i)
            if (s->peers[i].ever_joined) slots_used++;
         np_packet_t ann;
         if (np_pack_announce(&ann, s->cfg.port, s->cfg.compat.md5,
                              s->cfg.compat.core_build_hash,
                              s->cfg.player_name[0] ? s->cfg.player_name : "host",
                              slots_used))
         {
            uint8_t buf[NP_MAX_PACKET];
            size_t len = 0;
            if (np_packet_encode(&ann, buf, sizeof(buf), &len))
               np_multicast_send(s->transport, buf, len, NP_DISCOVERY_PORT);
         }
      }
   }
   else /* CLIENT */
   {
      /* (Re)send HELLO while joining (loss resilience on lossy hotspots). */
      if (s->state == NP_STATE_JOINING)
      {
         if (s->discovery_pending)
         {
            np_send_hello(s, &s->discovery_addr);
            s->discovery_pending = 0;
            s->last_hello_us = now_us;
         }
         else if (s->cfg.have_host_addr &&
                  now_us - s->last_hello_us >= NP_KEEPALIVE_INTERVAL_US)
         {
            np_send_hello(s, &s->cfg.host_addr);
            s->last_hello_us = now_us;
         }

         if (now_us - s->start_time_us >= NP_JOIN_TIMEOUT_US)
         {
            s->state = NP_STATE_FAILED;
            s->last_reject_reason = NP_REJECT_INTERNAL;
            np_log(s, "join timed out");
         }
      }

      if (s->state == NP_STATE_WAITING_START &&
          now_us - s->start_time_us >= NP_WAIT_START_TIMEOUT_US)
      {
         s->state = NP_STATE_FAILED;
         np_log(s, "timed out waiting for START");
      }

      /* Keepalive PING -> RTT measurement + host progress info. */
      if (s->state == NP_STATE_RUNNING && s->peers[0].connected &&
          !s->ping_pending &&
          now_us - s->last_ping_us >= NP_KEEPALIVE_INTERVAL_US)
      {
         s->last_ping_us = now_us;
         s->ping_send_us = now_us;
         s->ping_pending = 1;
         np_packet_t ping;
         if (np_pack_ping(&ping, s->session_id, (uint8_t)s->local_slot, s->np_frame))
            send_packet(s, &ping, &s->peers[0].addr);
      }

      /* Host reachability: timeout + explicit escalation. */
      if (s->state == NP_STATE_RUNNING && s->peers[0].connected &&
          now_us - s->peers[0].last_seen_us >= NP_PEER_TIMEOUT_US)
      {
         s->peers[0].connected = 0;
         s->host_reachable = 0;
         if (s->host_lost_since_us == 0)
            s->host_lost_since_us = now_us;
         np_log(s, "host unreachable (no packets for %lld ms)",
                (long long)(NP_PEER_TIMEOUT_US / 1000));
      }
      if (s->host_lost_since_us != 0 &&
          now_us - s->host_lost_since_us >= s->cfg.host_lost_desync_us)
      {
         np_mark_desynced(s, "host lost beyond timeout");
         return;
      }
   }

   /* 4. Peer timeouts (host side). */
   if (s->cfg.role == NP_ROLE_HOST)
   {
      for (int i = 0; i < NP_MAX_PLAYERS; ++i)
      {
         np_peer_t *p = &s->peers[i];
         if (p->connected && p->last_seen_us != 0 &&
             now_us - p->last_seen_us >= NP_PEER_TIMEOUT_US)
         {
            p->connected = 0;
            ring_reset(&s->rings[i]);
            np_log(s, "player slot %d timed out (gen %u)", i + 1,
                   (unsigned)p->generation);
         }
      }
   }

   /* 5. Advance the netplay frame (sequence number; may wrap). */
   if (s->state == NP_STATE_RUNNING)
   {
      s->np_frame++;
      np_advance_neutral_base(s);
   }
}

/* --- input serving ------------------------------------------------------------- */

bool np_session_serve_input(np_session_t *s, int port, uint32_t *buttons)
{
   if (!s || s->state != NP_STATE_RUNNING)
      return false;
   if (port < 0 || port >= NP_MAX_PLAYERS)
      return false;
   if (buttons)
      *buttons = s->served[port];
   return true;
}

bool np_session_governs_port(np_session_t *s, int port)
{
   return s && s->state == NP_STATE_RUNNING &&
          port >= 0 && port < NP_MAX_PLAYERS;
}

bool np_session_is_remote_port(np_session_t *s, int port)
{
   if (!s || s->state != NP_STATE_RUNNING)
      return false;
   if (port < 0 || port >= NP_MAX_PLAYERS)
      return false;
   return port != s->local_slot;
}

/* --- introspection ---------------------------------------------------------------- */

np_state_t np_session_state(np_session_t *s)
{
   return s ? s->state : NP_STATE_IDLE;
}

int np_session_local_slot(np_session_t *s)
{
   return s ? s->local_slot : -1;
}

int np_session_local_input_port(np_session_t *s)
{
   return s ? s->cfg.local_input_port : -1;
}

void np_session_get_stats(np_session_t *s, np_stats_t *out)
{
   if (!s || !out)
      return;
   memset(out, 0, sizeof(*out));
   out->state = s->state;
   out->local_slot = s->local_slot;
   out->local_input_port = s->cfg.local_input_port;
   out->session_id = s->session_id;
   out->np_frame = s->np_frame;
   out->rtt_us = s->rtt_us;
   out->jitter_us = s->jitter_ema_x16 / 16;
   out->degraded_frames = s->degraded_frames;
   out->neutral_frames = s->neutral_frames;
   out->self_neutral_frames = s->self_neutral_frames;
   out->late_degrade_events = s->late_degrade_events;
   out->desync_flags = s->desync_flags;
   out->last_reject_reason = s->last_reject_reason;
   out->host_reachable = s->host_reachable;
   out->desynced = s->desynced;
   uint8_t mask = 0;
   for (int i = 0; i < NP_MAX_PLAYERS; ++i)
   {
      out->peer_last_input_frame[i] = s->peers[i].last_input_frame;
      out->peer_progress_frame[i] = s->peers[i].exec_frame;
      out->slot_generation[i] = s->peers[i].generation;
      int32_t lag = NP_FRAME_DIFF(s->np_frame, s->peers[i].exec_frame);
      out->peer_lag[i] = (lag < 0) ? 0 : (lag > 9999 ? 9999 : lag);
      if (s->peers[i].connected)
         mask |= (uint8_t)(1u << i);
   }
   out->players_connected = mask;
}

const char *np_state_name(np_state_t st)
{
   switch (st)
   {
      case NP_STATE_IDLE:          return "IDLE";
      case NP_STATE_HOSTING:       return "HOSTING";
      case NP_STATE_JOINING:       return "JOINING";
      case NP_STATE_WAITING_START: return "WAITING_START";
      case NP_STATE_RUNNING:       return "RUNNING";
      case NP_STATE_DESYNCED:      return "DESYNCHED";
      case NP_STATE_FAILED:        return "FAILED";
      case NP_STATE_CLOSED:        return "CLOSED";
      default:                     return "?";
   }
}

void np_session_status_string(np_session_t *s, char *buf, int bufcap)
{
   if (!s || !buf || bufcap <= 0)
      return;
   np_stats_t st;
   np_session_get_stats(s, &st);
   if (s->state == NP_STATE_RUNNING)
      snprintf(buf, (size_t)bufcap,
               "state=RUNNING slot=%d local_port=%d frame=%u players=0x%X "
               "rtt=%uus jitter=%uus degraded=%llu neutral=%llu self_neutral=%llu "
               "late=%llu host=%s",
               st.local_slot, st.local_input_port, (unsigned)st.np_frame,
               st.players_connected, (unsigned)st.rtt_us, (unsigned)st.jitter_us,
               (unsigned long long)st.degraded_frames,
               (unsigned long long)st.neutral_frames,
               (unsigned long long)st.self_neutral_frames,
               (unsigned long long)st.late_degrade_events,
               st.host_reachable ? "ok" : "LOST");
   else if (s->state == NP_STATE_DESYNCED)
      snprintf(buf, (size_t)bufcap,
               "state=DESYNCHED slot=%d frame=%u degraded=%llu late=%llu "
               "serving=STOPPED",
               st.local_slot, (unsigned)st.np_frame,
               (unsigned long long)st.degraded_frames,
               (unsigned long long)st.late_degrade_events);
   else
      snprintf(buf, (size_t)bufcap, "state=%s slot=%d players=0x%X",
               np_state_name(s->state), st.local_slot, st.players_connected);
}

/* --- create/destroy ----------------------------------------------------------------- */

static bool validate_config(const np_session_config_t *cfg, char **err)
{
#define SET_ERR(m) do { if (err) { char *b = (char*)malloc(strlen(m) + 1); \
   if (b) { strcpy(b, m); *err = b; } } } while (0)

   if (cfg == NULL) { SET_ERR("null config"); return false; }
   if (cfg->transport == NULL) { SET_ERR("missing transport"); return false; }
   if (cfg->role != NP_ROLE_HOST && cfg->role != NP_ROLE_CLIENT)
   { SET_ERR("invalid role"); return false; }
   /* cfg->port is uint16_t: its range is inherently 0..65535, so only the
    * "unset (0)" case needs an explicit check (host must provide one). */
   if (cfg->role == NP_ROLE_HOST && cfg->port == 0)
   { SET_ERR("host requires an explicit port"); return false; }
   if (cfg->local_input_port < 0 || cfg->local_input_port > 3)
   { SET_ERR("local_input_port out of range (0-3)"); return false; }
   if (cfg->max_stall_us < 0 || cfg->max_stall_us > 2000000)
   { SET_ERR("max_stall_us out of range (0..2s)"); return false; }
   if (cfg->grace_us < 0 || cfg->grace_us > 60000000)
   { SET_ERR("grace_us out of range (0..60s)"); return false; }
   if (cfg->host_lost_desync_us < 0)
   { SET_ERR("host_lost_desync_us must be >= 0"); return false; }
   /* host_addr.port is uint16_t (range inherently 0..65535); a manual host
    * address must still specify a real port (non-zero). */
   if (cfg->role == NP_ROLE_CLIENT && cfg->have_host_addr &&
       cfg->host_addr.port == 0)
   { SET_ERR("host_addr port must not be 0"); return false; }
   return true;
#undef SET_ERR
}

np_session_t *np_session_create(const np_session_config_t *cfg)
{
   char *err = NULL;
   if (!validate_config(cfg, &err))
   {
      if (cfg && cfg->log)
         cfg->log(cfg->log_ctx, "config rejected: %s", err ? err : "?");
      free(err);
      return NULL;
   }

   np_session_t *s = (np_session_t *)calloc(1, sizeof(np_session_t));
   if (!s)
   {
      free(err);
      return NULL;
   }

   s->cfg = *cfg;
   s->cfg.delay_frames = clamp_delay(cfg->delay_frames > 0 ? cfg->delay_frames
                                                           : NP_DEFAULT_DELAY_FRAMES);
   s->cfg.max_stall_us = cfg->max_stall_us > 0 ? cfg->max_stall_us
                                               : NP_DEFAULT_MAX_STALL_US;
   s->cfg.grace_us = cfg->grace_us; /* 0 allowed (immediate START in tests) */
   if (s->cfg.host_lost_desync_us <= 0)
      s->cfg.host_lost_desync_us = NP_DEFAULT_HOST_LOST_DESYNC_US;
   if (s->cfg.port == 0)
      s->cfg.port = NP_DEFAULT_PORT;
   s->cfg.player_name[NP_NAME_SIZE] = '\0';

   s->transport = cfg->transport;
   s->state = NP_STATE_IDLE;
   s->local_slot = -1;
   s->neutral_base = cfg->start_frame;

   for (int i = 0; i < NP_MAX_PLAYERS; ++i)
      ring_reset(&s->rings[i]);

   free(err);
   return s;
}

void np_session_destroy(np_session_t *s)
{
   if (!s)
      return;
   if (s->state != NP_STATE_CLOSED && s->state != NP_STATE_IDLE)
      np_session_close(s, NP_DISC_USER);
   if (s->transport)
      np_transport_destroy(s->transport);
   free(s);
}
