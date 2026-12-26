/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64Plus-Next - netplay_session.c                                   *
 *   Local netplay session state machine + bounded-delay input sync.         *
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
#define NP_RECV_BUF              2048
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
#define NP_FRAME_PAST_TOLERANCE  8      /* accept inputs up to 8 frames behind */
#define NP_FRAME_FUTURE_TOLERANCE (NP_FRAME_WINDOW) /* accept inputs up to window ahead */
#ifndef NP_DEGRADED_LOG_INTERVAL
#define NP_DEGRADED_LOG_INTERVAL 60     /* frames between degraded logs */
#endif

#ifndef NP_DEFAULT_WAIT_BUDGET_US
#define NP_DEFAULT_WAIT_BUDGET_US 8000
#endif
#ifndef NP_DEFAULT_GRACE_US
#define NP_DEFAULT_GRACE_US       3000000
#endif

/* --- input ring (bounded, hole-tolerant, frame-indexed) ---------------- */

typedef struct {
   int      valid;
   uint32_t frame;
   uint32_t buttons;
} np_ring_entry_t;

typedef struct {
   uint32_t base;   /* oldest frame the ring can represent */
   uint32_t count;  /* filled span from base (holes have valid=0) */
   np_ring_entry_t entries[NP_FRAME_WINDOW];
} np_ring_t;

static void ring_reset(np_ring_t *r)
{
   r->base = 0;
   r->count = 0;
   memset(r->entries, 0, sizeof(r->entries));
}

static void ring_insert(np_ring_t *r, uint32_t frame, uint32_t buttons)
{
   /* Invariant: count <= NP_FRAME_WINDOW and entry index == (frame - base),
    * so the array behaves linearly and lookups never wrap ambiguously. */
   if (r->count == 0)
   {
      r->base = frame;
      r->count = 1;
   }
   else if (frame < r->base)
   {
      return; /* stale */
   }

   uint32_t off = frame - r->base;
   if (off >= NP_FRAME_WINDOW)
   {
      uint32_t shift = off - (NP_FRAME_WINDOW - 1);
      if (shift >= r->count)
      {
         /* Gap larger than the whole window: old data is irrelevant. */
         memset(r->entries, 0, sizeof(r->entries));
         r->base = frame;
         r->count = 0;
         off = 0;
      }
      else
      {
         /* Compact: drop the oldest `shift` entries, keeping index==offset. */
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
   if (r->count == 0 || frame < r->base)
      return 0;
   uint32_t off = frame - r->base;
   if (off >= r->count)
      return 0;
   const np_ring_entry_t *e = &r->entries[off]; /* off < count <= window */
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
   uint32_t  joined_at_frame;   /* host side: np_frame at welcome time */
   int64_t   last_seen_us;
   uint32_t  last_input_frame;
   uint32_t  last_buttons;
   int       hello_seen;        /* host side: dedup repeated HELLOs by address */
} np_peer_t;

/* --- session ------------------------------------------------------------ */

struct np_session {
   np_session_config_t cfg;
   np_transport_t *transport;   /* owned */

   np_state_t state;
   uint32_t   session_id;
   int        local_slot;
   uint32_t   np_frame;         /* frame to be executed next (RUNNING) */
   uint32_t   join_offset;      /* netplay frame at which WE entered lockstep */

   /* per-frame served input (immutable during the frame) */
   uint32_t   served_frame;
   uint32_t   served[NP_MAX_PLAYERS];

   np_ring_t  rings[NP_MAX_PLAYERS]; /* remote (and self-delayed) inputs */
   np_peer_t  peers[NP_MAX_PLAYERS];

   /* outgoing input queue (captured at frame start, flushed at frame end) */
   int        queued_valid;
   uint32_t   queued_frame;
   uint32_t   queued_buttons;

   /* timing */
   int64_t    start_time_us;    /* host_start / client_join */
   int64_t    running_since_us;
   int64_t    last_announce_us;
   int64_t    last_ping_us;
   int64_t    last_sync_us;
   int64_t    last_hello_us;
   int64_t    ping_send_us;
   int        ping_pending;

   /* discovery */
   int        discovery_pending;
   np_addr_t  discovery_addr;

   /* stats */
   uint32_t   rtt_us;
   uint32_t   jitter_ema_x16;   /* jitter * 16 for integer EMA */
   uint64_t   degraded_frames;
   uint64_t   neutral_frames;
   uint8_t    last_reject_reason;
   int        host_reachable;
   uint64_t   frames_since_degraded_log;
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

static uint32_t frame_saturating_sub(uint32_t a, uint32_t b)
{
   return (a > b) ? (a - b) : 0;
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

/* Is this frame index within the trusted window for incoming INPUT? */
static bool frame_in_window(np_session_t *s, uint32_t frame)
{
   uint32_t lo = frame_saturating_sub(s->np_frame, NP_FRAME_PAST_TOLERANCE);
   uint32_t hi = s->np_frame + NP_FRAME_FUTURE_TOLERANCE;
   return (frame >= lo && frame <= hi);
}

/* --- outgoing input ------------------------------------------------------ */

static void queue_local_input(np_session_t *s, uint32_t buttons)
{
   if (s->state != NP_STATE_RUNNING || s->local_slot < 0)
      return;
   uint32_t tag = s->np_frame + (uint32_t)s->cfg.delay_frames;
   s->queued_valid = 1;
   s->queued_frame = tag;
   s->queued_buttons = buttons;
   /* Store in our own ring so this device serves the same delayed state for
    * its own port (the delay model applies to everyone equally). */
   ring_insert(&s->rings[s->local_slot], tag, buttons);
}

static void flush_queued_input(np_session_t *s)
{
   if (!s->queued_valid)
      return;

   np_packet_t pkt;
   if (s->cfg.role == NP_ROLE_HOST)
   {
      if (!np_pack_input(&pkt, s->session_id, (uint8_t)s->local_slot,
                         s->queued_frame, s->queued_buttons, 0))
      {
         s->queued_valid = 0;
         return;
      }
      for (int i = 0; i < NP_MAX_PLAYERS; ++i)
      {
         np_peer_t *p = &s->peers[i];
         if (p->connected && p->has_addr && i != s->local_slot)
            send_packet(s, &pkt, &p->addr);
      }
   }
   else
   {
      np_peer_t *host = &s->peers[0];
      if (host->connected && host->has_addr)
      {
         if (np_pack_input(&pkt, s->session_id, (uint8_t)s->local_slot,
                           s->queued_frame, s->queued_buttons, 0))
            send_packet(s, &pkt, &host->addr);
      }
   }
   s->queued_valid = 0;
}

/* --- host relay ----------------------------------------------------------- */

static void host_relay_input(np_session_t *s, uint8_t from_slot,
                             uint32_t frame, uint32_t buttons)
{
   if (s->cfg.role != NP_ROLE_HOST)
      return;
   np_packet_t relay;
   if (!np_pack_input(&relay, s->session_id, from_slot, frame, buttons,
                      NP_INPUT_FLAG_RELAYED))
      return;
   for (int i = 0; i < NP_MAX_PLAYERS; ++i)
   {
      np_peer_t *p = &s->peers[i];
      if (p->connected && p->has_addr && i != from_slot && i != s->local_slot)
         send_packet(s, &relay, &p->addr);
   }
}

/* --- packet dispatch ------------------------------------------------------ */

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
      np_log(s, "netplay: rejecting '%s': ROM mismatch", name);
      np_pack_reject(&rej, s->session_id, NP_REJECT_ROM_MISMATCH);
      send_packet(s, &rej, src);
      return;
   }
   if (build != s->cfg.compat.core_build_hash)
   {
      np_log(s, "netplay: rejecting '%s': core build mismatch", name);
      np_pack_reject(&rej, s->session_id, NP_REJECT_CORE_MISMATCH);
      send_packet(s, &rej, src);
      return;
   }

   /* Repeated HELLO from an already-welcomed address: resend WELCOME (the
    * client may have missed it). Otherwise assign the lowest free slot;
    * the host itself owns slot 0. */
   np_peer_t *existing = peer_by_addr(s, src);
   int slot;
   np_peer_t *p;

   if (existing != NULL && existing->ever_joined)
   {
      slot = (int)(existing - s->peers);
      p = existing;
   }
   else
   {
      slot = -1;
      for (int i = 1; i < NP_MAX_PLAYERS; ++i)
         if (!s->peers[i].has_addr) { slot = i; break; }
      if (slot < 0)
      {
         np_log(s, "netplay: rejecting '%s': session full", name);
         np_pack_reject(&rej, s->session_id, NP_REJECT_SESSION_FULL);
         send_packet(s, &rej, src);
         return;
      }
      p = &s->peers[slot];
      p->addr = *src;
      p->has_addr = 1;
      p->connected = 1;
      p->ever_joined = 1;
      p->joined_at_frame = (s->state == NP_STATE_RUNNING) ? s->np_frame : 0;
      p->last_seen_us = np_monotonic_us();
      ring_reset(&s->rings[slot]);
   }

   p->hello_seen = 1;
   p->connected = 1; /* a retrying peer may have timed out earlier */
   p->last_seen_us = np_monotonic_us();

   np_packet_t wel;
   if (np_pack_welcome(&wel, s->session_id, (uint8_t)slot,
                       (uint8_t)s->cfg.delay_frames, NP_MAX_PLAYERS,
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

   if (!existing || !existing->ever_joined)
      np_log(s, "netplay: welcomed '%s' as player %d (slot %d)", name, slot + 1, slot);
}

static void handle_input(np_session_t *s, const np_packet_t *pkt,
                         const np_addr_t *src)
{
   uint8_t slot = 0;
   uint32_t frame = 0, buttons = 0;
   uint8_t flags = 0;
   if (!np_unpack_input(pkt, &slot, &frame, &buttons, &flags))
      return;

   /* Never trust arbitrary slots/frames: validate against the registry and
    * the bounded frame window. */
   if (slot >= NP_MAX_PLAYERS || (int)slot == s->local_slot)
      return;
   if (!frame_in_window(s, frame))
      return;

   if (s->cfg.role == NP_ROLE_HOST)
   {
      np_peer_t *p = peer_by_slot(s, slot);
      if (!p || !p->connected || !p->has_addr)
         return;
      /* Only accept direct INPUT from the owning peer's address. */
      if (!(p->addr.addr_be == src->addr_be && p->addr.port == src->port))
         return;
      ring_insert(&s->rings[slot], frame, buttons);
      p->last_input_frame = frame;
      p->last_buttons = buttons;
      p->last_seen_us = np_monotonic_us();
      host_relay_input(s, slot, frame, buttons);
   }
   else
   {
      /* Client: accept host's own input (slot 0) and host-relayed inputs. */
      np_peer_t *host = &s->peers[0];
      if (!host->connected || !host->has_addr)
         return;
      if (!(host->addr.addr_be == src->addr_be && host->addr.port == src->port))
         return;
      if (slot == 0)
      {
         host->last_input_frame = frame;
         host->last_buttons = buttons;
         host->last_seen_us = np_monotonic_us();
         host->connected = 1;
      }
      if ((flags & NP_INPUT_FLAG_RELAYED) && slot != 0)
      {
         np_peer_t *p = peer_by_slot(s, slot);
         if (p)
         {
            p->last_input_frame = frame;
            p->last_buttons = buttons;
         }
      }
      ring_insert(&s->rings[slot], frame, buttons);
   }
}

static void handle_welcome(np_session_t *s, const np_packet_t *pkt)
{
   if (s->cfg.role != NP_ROLE_CLIENT)
      return;
   if (s->state != NP_STATE_JOINING && s->state != NP_STATE_WAITING_START)
      return;

   uint8_t slot = 0, delay = 0, maxp = 0;
   uint8_t host_md5[16];
   uint32_t host_build = 0;
   if (!np_unpack_welcome(pkt, &slot, &delay, &maxp, host_md5, &host_build))
      return;
   if (pkt->session_id == 0)
      return;

   s->session_id = pkt->session_id;
   s->local_slot = slot;
   s->cfg.delay_frames = clamp_delay(delay);

   np_peer_t *host = &s->peers[0];
   host->connected = 1;
   host->ever_joined = 1;
   host->last_seen_us = np_monotonic_us();

   s->state = NP_STATE_WAITING_START;
   s->start_time_us = np_monotonic_us(); /* restart join timeout clock */
   np_log(s, "netplay: welcomed as player %d (slot %d), delay=%d; waiting for START",
          slot + 1, slot, s->cfg.delay_frames);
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
   np_log(s, "netplay: join rejected: %s", np_reject_name(reason));
}

static void handle_start(np_session_t *s, const np_packet_t *pkt)
{
   if (s->cfg.role != NP_ROLE_CLIENT)
      return;
   if (s->state == NP_STATE_RUNNING)
      return; /* idempotent re-broadcasts are ignored */
   if (s->state != NP_STATE_WAITING_START)
      return;

   s->np_frame = pkt->frame; /* start offset chosen by the host */
   s->join_offset = pkt->frame;
   s->served_frame = s->np_frame;
   s->state = NP_STATE_RUNNING;
   s->running_since_us = np_monotonic_us();
   s->host_reachable = 1;
   np_log(s, "netplay: lockstep started at frame %u", (unsigned)s->np_frame);
}

static void handle_sync(np_session_t *s, const np_packet_t *pkt)
{
   if (s->cfg.role != NP_ROLE_CLIENT)
      return;

   uint8_t connected[NP_MAX_PLAYERS];
   uint32_t last_frames[NP_MAX_PLAYERS];
   uint32_t host_frame = 0;
   if (!np_unpack_sync(pkt, &host_frame, connected, last_frames))
      return;

   np_peer_t *host = &s->peers[0];
   host->last_seen_us = np_monotonic_us();
   host->connected = 1;
   s->host_reachable = 1;

   for (int i = 0; i < NP_MAX_PLAYERS; ++i)
   {
      np_peer_t *p = &s->peers[i];
      if (i == 0)
         continue;
      if (connected[i] && !p->connected)
      {
         p->connected = 1;
         p->ever_joined = 1;
         np_log(s, "netplay: player %d connected", i + 1);
      }
      else if (!connected[i] && p->connected)
      {
         p->connected = 0;
         np_log(s, "netplay: player %d disconnected", i + 1);
      }
      p->last_input_frame = last_frames[i];
   }
}

static void handle_disconnect(np_session_t *s, const np_packet_t *pkt,
                              const np_addr_t *src)
{
   uint8_t reason = 0;
   if (!np_unpack_disconnect(pkt, &reason))
      return;

   if (s->cfg.role == NP_ROLE_CLIENT)
   {
      np_peer_t *host = &s->peers[0];
      if (host->addr.addr_be == src->addr_be && host->addr.port == src->port)
      {
         host->connected = 0;
         s->host_reachable = 0;
         np_log(s, "netplay: host disconnected (reason %u); remote inputs will be neutral",
                reason);
      }
      return;
   }

   /* Host: mark the leaving client. */
   np_peer_t *p = peer_by_addr(s, src);
   if (p)
   {
      p->connected = 0;
      np_log(s, "netplay: player slot %d disconnected (reason %u)",
             p - s->peers, reason);
   }
}

static void handle_ping_pong(np_session_t *s, const np_packet_t *pkt,
                             const np_addr_t *src, int64_t now_us)
{
   uint32_t echoed = 0;
   if (!np_unpack_ping_frame(pkt, &echoed))
      return;

   if (pkt->type == NP_MSG_PING)
   {
      np_peer_t *p = peer_by_addr(s, src);
      if (p)
         p->last_seen_us = now_us;
      if (s->cfg.role == NP_ROLE_HOST)
      {
         np_packet_t pong;
         if (np_pack_pong(&pong, s->session_id,
                          (uint8_t)(p ? (int)(p - s->peers) : (int)NP_SLOT_NONE), echoed))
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
         /* integer EMA of |rtt - previous rtt|, scaled x16 */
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
   np_log(s, "netplay: discovery found session '%s' on %u (slots used: %d)",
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
         break;
      if (n < 0)
         break;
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
         case NP_MSG_SYNC:       handle_sync(s, &pkt); break;
         case NP_MSG_DISCONNECT: handle_disconnect(s, &pkt, &src); break;
         case NP_MSG_PING:
         case NP_MSG_PONG:       handle_ping_pong(s, &pkt, &src, recv_us); break;
         case NP_MSG_ANNOUNCE:   handle_announce(s, &pkt, &src); break;
         default: break;
      }
   }
   return processed;
}

/* --- host/client lifecycle ---------------------------------------------- */

int np_session_host_start(np_session_t *s)
{
   if (!s || s->cfg.role != NP_ROLE_HOST || !s->transport)
      return -1;
   if (s->state != NP_STATE_IDLE)
      return -1;

   s->local_slot = 0;
   s->session_id = (uint32_t)(np_monotonic_us() & 0x7FFFFFFFu) | 1u;
   s->state = NP_STATE_HOSTING;
   s->start_time_us = np_monotonic_us();
   s->last_announce_us = 0;

   for (int i = 0; i < NP_MAX_PLAYERS; ++i)
      ring_reset(&s->rings[i]);

   np_log(s, "netplay: hosting session %08X on port %u (grace %lld ms, delay %d)",
          s->session_id, (unsigned)s->cfg.port,
          (long long)(s->cfg.grace_us / 1000), s->cfg.delay_frames);
   return 0;
}

static void send_hello(np_session_t *s, const np_addr_t *dst)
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
      send_hello(s, &s->cfg.host_addr);
      s->last_hello_us = np_monotonic_us();
      char addrstr[64];
      np_addr_format(&s->cfg.host_addr, addrstr, sizeof(addrstr));
      np_log(s, "netplay: joining host %s ...", addrstr);
   }
   else
   {
      np_log(s, "netplay: discovery mode - listening for sessions on " NP_MULTICAST_GROUP ":%d",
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
      if (np_pack_disconnect(&disc, s->session_id,
                             (uint8_t)(s->local_slot >= 0 ? s->local_slot : (int)NP_SLOT_NONE),
                             reason))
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
   np_log(s, "netplay: session closed (reason %u)", reason);
}

/* --- per-frame stepping ---------------------------------------------------- */

void np_session_begin_frame(np_session_t *s, int64_t now_us)
{
   if (!s || s->state != NP_STATE_RUNNING)
      return;

   /* Quick drain so freshly arrived inputs are visible before serving. */
   np_session_poll(s, now_us);

   uint32_t T = s->np_frame;
   s->served_frame = T;
   const uint32_t D = (uint32_t)s->cfg.delay_frames;

   for (int slot = 0; slot < NP_MAX_PLAYERS; ++slot)
   {
      uint32_t buttons = 0;

      if (slot == s->local_slot)
      {
         /* Own delayed snapshot (captured D frames ago). */
         if (ring_lookup(&s->rings[slot], T, &buttons))
            s->served[slot] = buttons;
         else
         {
            s->served[slot] = 0; /* neutral: startup window */
            s->neutral_frames++;
         }
         continue;
      }

      np_peer_t *p = &s->peers[slot];

      if (ring_lookup(&s->rings[slot], T, &buttons))
      {
         s->served[slot] = buttons;
         continue;
      }

      /* Wait only for slots currently known to be connected. The ring
       * lookup above already served buffered inputs, so this gate only
       * controls whether a *missing* input is waited for or instantly
       * neutralized. Disconnected/timed-out peers are therefore neutralized
       * without stalling every frame. */
      int known_connected = p->connected;
      /* Symmetric late-join window: inputs tagged before (join frame + D)
       * were sent before this device started listening, so both sides must
       * deterministically use NEUTRAL for those frames. The host uses the
       * peer's join frame; a client uses its own start offset. */
      uint32_t join_ref = (p->joined_at_frame > s->join_offset)
                          ? p->joined_at_frame : s->join_offset;
      /* The peer enters RUNNING at offset O during its end_frame and
       * immediately advances to O+1, so its first tagged input is O+1+D.
       * Cover T <= O+D symmetrically on both sides. */
      int late_join_window = (T < join_ref + D + 1);

      if (!known_connected || late_join_window)
      {
         /* No peer expected for this frame (or symmetric late-join window):
          * neutral without waiting - deterministic across devices. */
         s->served[slot] = 0;
         if (p->ever_joined)
            s->neutral_frames++;
         continue;
      }

      /* Bounded wait for the missing input. Never block longer than the
       * budget; never apply a late packet to a different frame. */
      int64_t deadline = now_us + s->cfg.wait_budget_us;
      int found = 0;
      while (np_monotonic_us() < deadline)
      {
         np_session_poll(s, np_monotonic_us());
         if (ring_lookup(&s->rings[slot], T, &buttons))
         {
            found = 1;
            break;
         }
         np_sleep_us(NP_WAIT_SLEEP_STEP_US);
      }

      if (found)
         s->served[slot] = buttons;
      else
      {
         s->served[slot] = 0; /* NEUTRAL fallback */
         s->degraded_frames++;
         s->frames_since_degraded_log++;
         if (s->frames_since_degraded_log >= NP_DEGRADED_LOG_INTERVAL)
         {
            s->frames_since_degraded_log = 0;
            np_log(s, "netplay: input for slot %d frame %u missing after %lld us; using neutral",
                   slot + 1, (unsigned)T, (long long)s->cfg.wait_budget_us);
         }
      }
   }
}

void np_session_submit_local_input(np_session_t *s, uint32_t buttons)
{
   if (!s)
      return;
   queue_local_input(s, buttons);
}

void np_session_end_frame(np_session_t *s, int64_t now_us)
{
   if (!s || s->state == NP_STATE_CLOSED || s->state == NP_STATE_IDLE)
      return;

   /* 1. Flush our captured input for the frame that just executed. */
   flush_queued_input(s);

   /* 2. Drain + process the network. */
   np_session_poll(s, now_us);

   /* 3. Periodic host/client housekeeping. */
   if (s->cfg.role == NP_ROLE_HOST)
   {
      /* Grace period elapsed? Enter lockstep and tell everyone. */
      if (s->state == NP_STATE_HOSTING &&
          now_us - s->start_time_us >= s->cfg.grace_us)
      {
         s->state = NP_STATE_RUNNING;
         s->np_frame = 0;
         s->served_frame = 0;
         s->running_since_us = now_us;
         np_packet_t start;
         if (np_pack_start(&start, s->session_id, 0))
         {
            for (int i = 0; i < NP_MAX_PLAYERS; ++i)
               if (s->peers[i].connected && s->peers[i].has_addr)
                  send_packet(s, &start, &s->peers[i].addr);
         }
         np_log(s, "netplay: lockstep started at frame 0 (session %08X)",
                s->session_id);
      }

      /* Re-broadcast START every second so clients that missed it (or joined
       * during the grace period) can still enter; idempotent on clients. */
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
         uint8_t connected[NP_MAX_PLAYERS];
         uint32_t last_frames[NP_MAX_PLAYERS];
         for (int i = 0; i < NP_MAX_PLAYERS; ++i)
         {
            connected[i] = (uint8_t)(s->peers[i].connected ? 1 : 0);
            last_frames[i] = s->peers[i].last_input_frame;
         }
         np_packet_t sync;
         if (np_pack_sync(&sync, s->session_id, s->np_frame, connected, last_frames))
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
      /* (Re)send HELLO while joining. */
      if (s->state == NP_STATE_JOINING)
      {
         if (s->discovery_pending)
         {
            send_hello(s, &s->discovery_addr);
            s->discovery_pending = 0;
            s->last_hello_us = now_us;
         }
         else if (!s->cfg.have_host_addr &&
                  now_us - s->last_hello_us >= NP_KEEPALIVE_INTERVAL_US)
         {
            /* nothing to send to: still discovery-listening */
            s->last_hello_us = now_us;
         }
         else if (s->cfg.have_host_addr &&
                  now_us - s->last_hello_us >= NP_KEEPALIVE_INTERVAL_US)
         {
            send_hello(s, &s->cfg.host_addr);
            s->last_hello_us = now_us;
         }

         if (now_us - s->start_time_us >= NP_JOIN_TIMEOUT_US)
         {
            s->state = NP_STATE_FAILED;
            s->last_reject_reason = NP_REJECT_INTERNAL;
            np_log(s, "netplay: join timed out");
         }
      }

      if (s->state == NP_STATE_WAITING_START &&
          now_us - s->start_time_us >= NP_WAIT_START_TIMEOUT_US)
      {
         s->state = NP_STATE_FAILED;
         np_log(s, "netplay: timed out waiting for START");
      }

      /* Keepalive PING -> RTT measurement. */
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

      /* Host reachability timeout. */
      if (s->state == NP_STATE_RUNNING && s->peers[0].connected &&
          now_us - s->peers[0].last_seen_us >= NP_PEER_TIMEOUT_US)
      {
         s->peers[0].connected = 0;
         s->host_reachable = 0;
         np_log(s, "netplay: host unreachable (no packets for 10s); remote inputs neutral");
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
            np_log(s, "netplay: player slot %d timed out", i + 1);
         }
      }
   }

   /* 5. Advance the netplay frame. */
   if (s->state == NP_STATE_RUNNING)
      s->np_frame++;
}

/* --- input serving ---------------------------------------------------------- */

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

/* --- introspection ---------------------------------------------------------- */

np_state_t np_session_state(np_session_t *s)
{
   return s ? s->state : NP_STATE_IDLE;
}

int np_session_local_slot(np_session_t *s)
{
   return s ? s->local_slot : -1;
}

void np_session_get_stats(np_session_t *s, np_stats_t *out)
{
   if (!s || !out)
      return;
   memset(out, 0, sizeof(*out));
   out->state = s->state;
   out->local_slot = s->local_slot;
   out->session_id = s->session_id;
   out->np_frame = s->np_frame;
   out->rtt_us = s->rtt_us;
   out->jitter_us = s->jitter_ema_x16 / 16;
   out->degraded_frames = s->degraded_frames;
   out->neutral_frames = s->neutral_frames;
   out->last_reject_reason = s->last_reject_reason;
   out->host_reachable = s->host_reachable;
   uint8_t mask = 0;
   for (int i = 0; i < NP_MAX_PLAYERS; ++i)
   {
      out->peer_last_input_frame[i] = s->peers[i].last_input_frame;
      int32_t lag = (int32_t)(s->np_frame - s->peers[i].last_input_frame);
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
               "state=RUNNING slot=%d frame=%u players=0x%X rtt=%uus jitter=%uus degraded=%llu neutral=%llu host=%s",
               st.local_slot, (unsigned)st.np_frame, st.players_connected,
               (unsigned)st.rtt_us, (unsigned)st.jitter_us,
               (unsigned long long)st.degraded_frames,
               (unsigned long long)st.neutral_frames,
               st.host_reachable ? "ok" : "LOST");
   else
      snprintf(buf, (size_t)bufcap, "state=%s slot=%d players=0x%X",
               np_state_name(s->state), st.local_slot, st.players_connected);
}

/* --- create/destroy ------------------------------------------------------------ */

np_session_t *np_session_create(const np_session_config_t *cfg)
{
   if (!cfg || !cfg->transport)
      return NULL;
   if (cfg->role != NP_ROLE_HOST && cfg->role != NP_ROLE_CLIENT)
      return NULL;

   np_session_t *s = (np_session_t *)calloc(1, sizeof(np_session_t));
   if (!s)
      return NULL;

   s->cfg = *cfg;
   s->cfg.delay_frames = clamp_delay(cfg->delay_frames > 0 ? cfg->delay_frames
                                                           : NP_DEFAULT_DELAY_FRAMES);
   if (s->cfg.wait_budget_us <= 0)
      s->cfg.wait_budget_us = NP_DEFAULT_WAIT_BUDGET_US;
   if (s->cfg.grace_us <= 0)
      s->cfg.grace_us = NP_DEFAULT_GRACE_US;
   if (s->cfg.port == 0)
      s->cfg.port = NP_DEFAULT_PORT;
   s->cfg.player_name[NP_NAME_SIZE] = '\0';

   s->transport = cfg->transport;
   s->state = NP_STATE_IDLE;
   s->local_slot = -1;

   for (int i = 0; i < NP_MAX_PLAYERS; ++i)
      ring_reset(&s->rings[i]);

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