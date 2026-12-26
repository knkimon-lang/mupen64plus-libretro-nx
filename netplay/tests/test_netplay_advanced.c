/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64Plus-Next - tests/test_netplay_advanced.c                      *
 *   Advanced deterministic netplay tests (task section 3):                *
 *     - local input port 0 mapped to remote slot 1 (capture callback)     *
 *     - slow-peer input arriving within the bounded wait (pacing)         *
 *     - temporary stalls and recovery (DEGRADE symmetry)                  *
 *     - consecutive packet loss + reordering                              *
 *     - player slot reuse (generations, stale packet rejection)           *
 *     - all four controller slots + analog/button fidelity                *
 *     - frame-counter wraparound (start near 2^32)                        *
 *     - host departure escalation to DESYNCED (never silent)              *
 *     - repeated session create/destroy without stale state               *
 *                                                                         *
 *   Runs over the in-memory loopback bus; existing suites are unchanged.   *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "../netplay_session.h"
#include "loopback_transport.h"

static int g_run = 0, g_failed = 0;
static const char *g_test = "";

#define CHECK(cond, msg) do { g_run++; if (!(cond)) { g_failed++; \
   fprintf(stderr, "  FAIL [%s] (line %d): %s\n", g_test, __LINE__, msg); } } while (0)

#define RUN(fn) do { g_test = #fn; printf("[RUN ] %s\n", #fn); fn(); } while (0)

#define D 2   /* delay frames for these tests */

/* ------------------------------------------------------------------ */
/* fixtures                                                             */
/* ------------------------------------------------------------------ */

typedef struct {
   np_session_t   *sess;
   np_addr_t       addr;
   uint32_t        base;
} npdev_t;

static lb_bus_t *g_bus;

static np_compat_t mkcompat(uint8_t seed)
{
   np_compat_t c;
   memset(&c, 0, sizeof(c));
   memset(c.md5, seed, 16);
   c.core_build_hash = 0x1234u;
   c.proto_version = NP_PROTOCOL_VERSION;
   return c;
}

static np_session_config_t basecfg(np_role_t role, np_addr_t host_addr)
{
   np_session_config_t cfg;
   memset(&cfg, 0, sizeof(cfg));
   cfg.role = role;
   cfg.port = NP_DEFAULT_PORT;
   cfg.host_addr = host_addr;
   cfg.have_host_addr = (role == NP_ROLE_CLIENT);
   cfg.delay_frames = D;
   cfg.max_stall_us = 2000;         /* fast bounded waits for tests */
   cfg.grace_us = 1;                /* immediate START */
   cfg.host_lost_desync_us = 5000000;
   cfg.local_input_port = 0;
   cfg.start_frame = 0;
   cfg.compat = mkcompat(0x5A);
   cfg.log = NULL;
   return cfg;
}

static npdev_t *mkdev(np_addr_t addr, uint32_t base, np_session_config_t cfg)
{
   npdev_t *d = (npdev_t *)calloc(1, sizeof(npdev_t));
   d->addr = addr;
   d->base = base;
   d->sess = np_session_create(&cfg);
   if (!d->sess) { free(d); return NULL; }
   return d;
}

static void dev_destroy(npdev_t *d)
{
   if (d) { np_session_destroy(d->sess); free(d); }
}

static uint32_t pat(const npdev_t *d, uint32_t frame)
{
   return d->base | (frame & 0x0FFFFFFFu);
}

static void step(npdev_t *d, int sleep_us)
{
   np_session_begin_frame(d->sess, np_monotonic_us());
   np_session_end_frame(d->sess, np_monotonic_us());
   if (sleep_us > 0) np_sleep_us(sleep_us);
}

static void step_with(npdev_t *d, uint32_t buttons)
{
   np_session_begin_frame(d->sess, np_monotonic_us());
   np_session_submit_local_input(d->sess, buttons);
   np_session_end_frame(d->sess, np_monotonic_us());
}

static uint32_t served(npdev_t *d, int slot)
{
   uint32_t v = 0xDEADBEEFu;
   np_session_serve_input(d->sess, slot, &v);
   return v;
}

static uint32_t curframe(npdev_t *d)
{
   np_stats_t st;
   np_session_get_stats(d->sess, &st);
   return st.np_frame;
}

/* Two-device handshake; steps both with pattern inputs. Returns 1 on RUNNING.
 * *frame_out receives the shared netplay frame (from host stats). */
static int handshake2(npdev_t *h, npdev_t *c, uint32_t *frame_out)
{
   np_session_host_start(h->sess);
   np_session_client_join(c->sess);
   for (int i = 0; i < 20; ++i)
   {
      step_with(h, pat(h, curframe(h)));
      step_with(c, pat(c, curframe(c)));
      if (np_session_state(h->sess) == NP_STATE_RUNNING &&
          np_session_state(c->sess) == NP_STATE_RUNNING)
      {
         *frame_out = curframe(h);
         return 1;
      }
   }
   return 0;
}

/* Aligned warmup: both devices step with pattern inputs. */
static void warmup2(npdev_t *h, npdev_t *c, int rounds)
{
   for (int i = 0; i < rounds; ++i)
   {
      step_with(h, pat(h, curframe(h)));
      step_with(c, pat(c, curframe(c)));
   }
}

/* Inject a raw INPUT packet from `src` to `dst` on the bus. */
static bool inject_input(lb_bus_t *bus, np_addr_t *src, np_addr_t *dst,
                         uint32_t session_id, uint8_t slot, uint32_t frame,
                         uint32_t buttons, uint8_t generation)
{
   np_packet_t pkt;
   uint8_t buf[NP_MAX_PACKET];
   size_t len = 0;
   if (!np_pack_input(&pkt, session_id, slot, frame, buttons, generation, 0))
      return false;
   if (!np_packet_encode(&pkt, buf, sizeof(buf), &len))
      return false;
   lb_bus_inject(bus, src, dst, buf, len);
   return true;
}

/* ------------------------------------------------------------------ */
/* capture spy (local input port mapping)                               */
/* ------------------------------------------------------------------ */

typedef struct {
   int      last_port;
   int      calls;
   uint32_t value;
} capture_spy_t;

static void capture_spy(void *ctx, int port, uint32_t *buttons)
{
   capture_spy_t *s = (capture_spy_t *)ctx;
   s->last_port = port;
   s->calls++;
   *buttons = s->value;
}

/* ------------------------------------------------------------------ */
/* 1. local input port 0 -> remote slot 1                               */
/* ------------------------------------------------------------------ */

static void test_local_port_mapping(void)
{
   g_bus = lb_bus_create();
   np_addr_t ah = LB_ADDR_HOST, a1 = LB_ADDR_C1;

   np_session_config_t hcfg = basecfg(NP_ROLE_HOST, ah);
   hcfg.transport = lb_endpoint_create(g_bus, ah, 0);
   npdev_t *h = mkdev(ah, 0x10000000u, hcfg);

   capture_spy_t spy;
   memset(&spy, 0, sizeof(spy));
   spy.value = 0x20000042u; /* distinctive: button + analog-ish bits */

   np_session_config_t ccfg = basecfg(NP_ROLE_CLIENT, ah);
   ccfg.transport = lb_endpoint_create(g_bus, a1, 0);
   ccfg.local_input_port = 0;      /* touchscreen lives on frontend port 0 */
   ccfg.capture_fn = capture_spy;
   ccfg.capture_ctx = &spy;
   npdev_t *c = mkdev(a1, 0x20000000u, ccfg);

   CHECK(h && c, "sessions created");
   np_session_host_start(h->sess);
   np_session_client_join(c->sess);

   /* Handshake WITHOUT submitting client input (capture_fn feeds it). */
   int ok = 0;
   for (int i = 0; i < 20 && !ok; ++i)
   {
      step_with(h, pat(h, curframe(h)));
      step(c, 0); /* client: begin captures via spy; no submit */
      ok = (np_session_state(h->sess) == NP_STATE_RUNNING &&
            np_session_state(c->sess) == NP_STATE_RUNNING);
   }
   CHECK(ok, "handshake with capture_fn client");
   CHECK(np_session_local_slot(c->sess) == 1, "client is slot 1");
   CHECK(np_session_local_input_port(c->sess) == 0, "local input port is 0");

   /* Run aligned rounds; client input comes from the spy (port 0). */
   for (int i = 0; i < 4 * D + 8; ++i)
   {
      step_with(h, pat(h, curframe(h)));
      step(c, 0);
   }

   CHECK(spy.calls > 0, "capture callback invoked");
   CHECK(spy.last_port == 0, "capture reads frontend port 0 (NOT slot 1)");

   /* Host must serve the client's captured value under slot 1. */
   uint32_t F = curframe(h);
   np_session_begin_frame(h->sess, np_monotonic_us());
   uint32_t v1 = served(h, 1);
   np_session_submit_local_input(h->sess, pat(h, F));
   np_session_end_frame(h->sess, np_monotonic_us());
   CHECK(v1 == spy.value, "host serves captured local-port input under slot 1");

   dev_destroy(h); dev_destroy(c);
   lb_bus_destroy(g_bus); g_bus = NULL;
}

/* ------------------------------------------------------------------ */
/* 2. slow peer: input arrives within the bounded wait (pacing)         */
/* ------------------------------------------------------------------ */

static void test_slow_peer_input_within_budget(void)
{
   g_bus = lb_bus_create();
   np_addr_t ah = LB_ADDR_HOST, a1 = LB_ADDR_C1;

   np_session_config_t hcfg = basecfg(NP_ROLE_HOST, ah);
   hcfg.transport = lb_endpoint_create(g_bus, ah, 0);
   npdev_t *h = mkdev(ah, 0x10000000u, hcfg);

   np_session_config_t ccfg = basecfg(NP_ROLE_CLIENT, ah);
   ccfg.transport = lb_endpoint_create(g_bus, a1, 0);
   npdev_t *c = mkdev(a1, 0x20000000u, ccfg);

   uint32_t frame = 0;
   CHECK(handshake2(h, c, &frame), "handshake");
   warmup2(h, c, 4 * D + 6);

   /* Model a slow (e.g. 30 FPS) client: its input for the host's upcoming
    * frame is late but WILL arrive within the host's bounded wait. We
    * pre-stage the packet (the loopback delivers it at the host's first
    * poll inside the wait) with the exact value the client will serve for
    * its own slot at that frame: pat(c, F - D). */
   np_stats_t sth;
   np_session_get_stats(h->sess, &sth);
   uint32_t F = sth.np_frame;
   uint8_t gen1 = sth.slot_generation[1];
   CHECK(inject_input(g_bus, &a1, &ah, sth.session_id, 1, F,
                      pat(c, F - D), gen1), "staged slow-peer input");

   uint64_t deg0 = sth.degraded_frames;

   /* Host executes frame F: the wait resolves with the staged input. */
   np_session_begin_frame(h->sess, np_monotonic_us());
   uint32_t v1 = served(h, 1);
   np_session_submit_local_input(h->sess, pat(h, F));
   np_session_end_frame(h->sess, np_monotonic_us());

   CHECK(v1 == pat(c, F - D),
         "slow-peer input used correctly (no neutral, no misapplied frame)");
   np_stats_t st1;
   np_session_get_stats(h->sess, &st1);
   CHECK(st1.degraded_frames == deg0, "no degradation for in-budget input");
   CHECK(np_session_state(h->sess) == NP_STATE_RUNNING, "host RUNNING");

   /* Client keeps running; both stay aligned (frames equal). */
   step_with(c, pat(c, curframe(c)));
   np_stats_t stc;
   np_session_get_stats(c->sess, &stc);
   CHECK((int32_t)(st1.np_frame - stc.np_frame) == 1 ||
         (int32_t)(st1.np_frame - stc.np_frame) == 0,
         "frame counters stay adjacent (bounded scheduling difference)");

   dev_destroy(h); dev_destroy(c);
   lb_bus_destroy(g_bus); g_bus = NULL;
}

/* ------------------------------------------------------------------ */
/* 3. temporary stall + recovery (DEGRADE symmetry)                     */
/* ------------------------------------------------------------------ */

static void test_stall_and_recovery(void)
{
   g_bus = lb_bus_create();
   np_addr_t ah = LB_ADDR_HOST, a1 = LB_ADDR_C1;

   np_session_config_t hcfg = basecfg(NP_ROLE_HOST, ah);
   hcfg.transport = lb_endpoint_create(g_bus, ah, 0);
   npdev_t *h = mkdev(ah, 0x10000000u, hcfg);

   np_session_config_t ccfg = basecfg(NP_ROLE_CLIENT, ah);
   ccfg.transport = lb_endpoint_create(g_bus, a1, 0);
   npdev_t *c = mkdev(a1, 0x20000000u, ccfg);

   uint32_t frame = 0;
   CHECK(handshake2(h, c, &frame), "handshake");
   warmup2(h, c, 4 * D + 6);

   np_stats_t st0;
   np_session_get_stats(h->sess, &st0);
   uint64_t deg0 = st0.degraded_frames;

   /* STALL: client stops stepping; host runs 4 rounds alone. Each host
    * round waits (bounded), then neutralizes the client's missing input
    * and emits DEGRADE notices. */
   for (int i = 0; i < 4; ++i)
      step_with(h, pat(h, curframe(h)));

   np_stats_t st1;
   np_session_get_stats(h->sess, &st1);
   CHECK(st1.degraded_frames >= deg0 + 1,
         "host counted degraded frames during client stall");
   CHECK(np_session_state(h->sess) == NP_STATE_RUNNING,
         "host still RUNNING during stall (degraded, not desynced)");

   /* RECOVERY: client resumes and catches up frame-by-frame. Queued DEGRADE
    * notices make it neutralize its own port exactly where the host did -
    * histories stay identical. */
   int guard = 0;
   while (guard++ < 64)
   {
      if (curframe(c) >= curframe(h))
         break;
      step_with(c, pat(c, curframe(c)));
   }
   CHECK(guard < 64, "client caught up to host frame");

   np_stats_t stc1;
   np_session_get_stats(c->sess, &stc1);
   CHECK(np_session_state(c->sess) == NP_STATE_RUNNING,
         "client RUNNING after stall recovery");
   CHECK(stc1.late_degrade_events == 0,
         "no late-degrade divergence flags after recovery");
   CHECK(stc1.desynced == 0, "not desynced after recovery");
   CHECK(stc1.self_neutral_frames >= 1,
         "client neutralized its own port via DEGRADE directive (symmetry)");

   /* Aligned rounds again: real inputs flow, no NEW degradation. */
   uint64_t deg_after = st1.degraded_frames;
   warmup2(h, c, 4 * D + 4);
   np_stats_t st2;
   np_session_get_stats(h->sess, &st2);
   CHECK(st2.degraded_frames == deg_after,
         "no new degradation after recovery");

   dev_destroy(h); dev_destroy(c);
   lb_bus_destroy(g_bus); g_bus = NULL;
}

/* ------------------------------------------------------------------ */
/* 4a. consecutive packet loss                                         */
/* ------------------------------------------------------------------ */

static void test_consecutive_loss(void)
{
   g_bus = lb_bus_create();
   np_addr_t ah = LB_ADDR_HOST, a1 = LB_ADDR_C1;

   np_session_config_t hcfg = basecfg(NP_ROLE_HOST, ah);
   hcfg.transport = lb_endpoint_create(g_bus, ah, 0);
   npdev_t *h = mkdev(ah, 0x10000000u, hcfg);

   np_session_config_t ccfg = basecfg(NP_ROLE_CLIENT, ah);
   ccfg.transport = lb_endpoint_create(g_bus, a1, 0);
   npdev_t *c = mkdev(a1, 0x20000000u, ccfg);

   uint32_t frame = 0;
   CHECK(handshake2(h, c, &frame), "handshake");
   warmup2(h, c, 4 * D + 6);

   /* Drop the client's next outgoing packet on each of 3 consecutive rounds
    * (its INPUT flush). The single-tag repeat plus the host's bounded wait
    * absorb isolated loss; for any tag the host truly cannot resolve it
    * serves NEUTRAL and emits DEGRADE, so EVERY device applies the identical
    * neutralization and the histories stay symmetric. Stepping order here
    * matches warmup/recovery (host first) so the DEGRADE notices are applied
    * before the affected frames execute on the peer. */
   for (int i = 0; i < 3; ++i)
   {
      lb_bus_drop_next(g_bus, 1u << 1, 1); /* endpoint slot 1 = client */
      step_with(h, pat(h, curframe(h)));
      step_with(c, pat(c, curframe(c)));
   }

   /* A drop in the final D rounds neutralizes D rounds LATER, so flush that
    * tail with aligned rounds before judging the outcome. */
   warmup2(h, c, 4 * D + 8);

   np_stats_t st;
   np_session_get_stats(h->sess, &st);
   CHECK(st.degraded_frames >= 1, "host degraded on consecutive loss");
   CHECK(np_session_state(h->sess) == NP_STATE_RUNNING, "host RUNNING");

   np_stats_t stc;
   np_session_get_stats(c->sess, &stc);
   CHECK(np_session_state(c->sess) == NP_STATE_RUNNING, "client RUNNING");
   CHECK(stc.late_degrade_events == 0, "no divergence after consecutive loss");
   CHECK(stc.desynced == 0, "client not desynced after consecutive loss");

   /* Recovery is stable: with no further loss the degradation counter stops
    * growing (both devices replay the same symmetric neutralized history). */
   uint64_t deg_after = st.degraded_frames;
   warmup2(h, c, 4 * D + 4);
   np_stats_t st2;
   np_session_get_stats(h->sess, &st2);
   CHECK(st2.degraded_frames == deg_after, "no new degradation after recovery");

   dev_destroy(h); dev_destroy(c);
   lb_bus_destroy(g_bus); g_bus = NULL;
}

/* ------------------------------------------------------------------ */
/* 4b. reordering: future tag arrives before its frame                  */
/* ------------------------------------------------------------------ */

static void test_reordering_future_tag(void)
{
   g_bus = lb_bus_create();
   np_addr_t ah = LB_ADDR_HOST, a1 = LB_ADDR_C1;

   np_session_config_t hcfg = basecfg(NP_ROLE_HOST, ah);
   hcfg.transport = lb_endpoint_create(g_bus, ah, 0);
   npdev_t *h = mkdev(ah, 0x10000000u, hcfg);

   np_session_config_t ccfg = basecfg(NP_ROLE_CLIENT, ah);
   ccfg.transport = lb_endpoint_create(g_bus, a1, 0);
   npdev_t *c = mkdev(a1, 0x20000000u, ccfg);

   uint32_t frame = 0;
   CHECK(handshake2(h, c, &frame), "handshake");
   warmup2(h, c, 4 * D + 6);

   /* The client's input for frame F+1 arrives BEFORE the input for frame F
    * (reordered delivery). Content matches what the client actually serves
    * for its own slot (pat(c, frame - D)), so histories stay consistent. */
   np_stats_t sth;
   np_session_get_stats(h->sess, &sth);
   uint32_t F = sth.np_frame;
   uint8_t gen1 = sth.slot_generation[1];
   CHECK(inject_input(g_bus, &a1, &ah, sth.session_id, 1, F + 1,
                      pat(c, F + 1 - D), gen1), "inject future tag F+1");
   CHECK(inject_input(g_bus, &a1, &ah, sth.session_id, 1, F,
                      pat(c, F - D), gen1), "inject late tag F");

   /* Host executes F: ring has F+1 (and possibly F) but the serving order
    * must never mix frames. Whatever the host serves at F is what it keeps;
    * at F+1 it must serve the F+1 value. */
   np_session_begin_frame(h->sess, np_monotonic_us());
   uint32_t vF = served(h, 1);
   np_session_submit_local_input(h->sess, pat(h, F));
   np_session_end_frame(h->sess, np_monotonic_us());

   np_session_begin_frame(h->sess, np_monotonic_us());
   uint32_t vF1 = served(h, 1);
   np_session_submit_local_input(h->sess, pat(h, F + 1));
   np_session_end_frame(h->sess, np_monotonic_us());

   CHECK(vF1 == pat(c, F + 1 - D),
         "future tag served at its OWN frame (never misapplied)");
   CHECK(vF == 0 || vF == pat(c, F - D),
         "frame F served either the late-injected value or neutral - both "
         "are deterministic outcomes");

   /* Both devices stay healthy. */
   np_stats_t st1, stc1;
   np_session_get_stats(h->sess, &st1);
   np_session_get_stats(c->sess, &stc1);
   CHECK(np_session_state(h->sess) == NP_STATE_RUNNING, "host RUNNING");
   CHECK(np_session_state(c->sess) == NP_STATE_RUNNING, "client RUNNING");
   CHECK(stc1.late_degrade_events == 0, "no divergence flags from reordering");

   dev_destroy(h); dev_destroy(c);
   lb_bus_destroy(g_bus); g_bus = NULL;
}

/* ------------------------------------------------------------------ */
/* 5. slot reuse + stale packet rejection (generations)                 */
/* ------------------------------------------------------------------ */

static void test_slot_reuse_and_stale_packets(void)
{
   g_bus = lb_bus_create();
   np_addr_t ah = LB_ADDR_HOST, a1 = LB_ADDR_C1, a2 = LB_ADDR_C2;

   np_session_config_t hcfg = basecfg(NP_ROLE_HOST, ah);
   hcfg.transport = lb_endpoint_create(g_bus, ah, 0);
   npdev_t *h = mkdev(ah, 0x10000000u, hcfg);

   np_session_config_t c1cfg = basecfg(NP_ROLE_CLIENT, ah);
   c1cfg.transport = lb_endpoint_create(g_bus, a1, 0);
   npdev_t *c1 = mkdev(a1, 0x20000000u, c1cfg);

   uint32_t frame = 0;
   CHECK(handshake2(h, c1, &frame), "handshake h+c1");
   warmup2(h, c1, 4 * D + 4);

   /* c1 leaves gracefully. */
   np_session_close(c1->sess, NP_DISC_USER);
   step_with(h, pat(h, curframe(h)));
   step_with(h, pat(h, curframe(h)));

   np_stats_t st;
   np_session_get_stats(h->sess, &st);
   CHECK((st.players_connected & (1u << 1)) == 0, "slot 1 freed after disconnect");
   uint8_t gen_old = st.slot_generation[1];

   /* New client (different address) reuses slot 1; generation must bump. */
   np_session_config_t c2cfg = basecfg(NP_ROLE_CLIENT, ah);
   c2cfg.transport = lb_endpoint_create(g_bus, a2, 0);
   npdev_t *c2 = mkdev(a2, 0x30000000u, c2cfg);
   np_session_client_join(c2->sess);

   int ok = 0;
   for (int i = 0; i < 20 && !ok; ++i)
   {
      step_with(h, pat(h, curframe(h)));
      step_with(c2, pat(c2, curframe(c2)));
      ok = (np_session_state(c2->sess) == NP_STATE_RUNNING);
   }
   CHECK(ok, "reusing client reaches RUNNING");
   CHECK(np_session_local_slot(c2->sess) == 1, "reused client gets slot 1");

   np_stats_t st2;
   np_session_get_stats(h->sess, &st2);
   CHECK(st2.slot_generation[1] != gen_old, "slot generation bumped on reuse");

   /* (a) Stale INPUT from the OLD connection (old generation) must drop. */
   uint32_t F = st2.np_frame;
   CHECK(inject_input(g_bus, &a1, &ah, st2.session_id, 1, F + 1,
                      0xBAD00001u, gen_old), "inject stale-gen INPUT");
   step_with(h, pat(h, curframe(h)));
   step_with(c2, pat(c2, curframe(c2)));
   np_session_begin_frame(h->sess, np_monotonic_us());
   uint32_t v = served(h, 1);
   np_session_submit_local_input(h->sess, pat(h, curframe(h)));
   np_session_end_frame(h->sess, np_monotonic_us());
   CHECK(v != 0xBAD00001u, "stale-generation INPUT rejected");

   /* (b) Stale DISCONNECT (old generation) must not kick the new client. */
   {
      np_packet_t disc;
      uint8_t buf[NP_MAX_PACKET];
      size_t len = 0;
      np_stats_t sth;
      np_session_get_stats(h->sess, &sth);
      CHECK(np_pack_disconnect(&disc, sth.session_id, 1, NP_DISC_USER, gen_old),
            "pack stale disconnect");
      CHECK(np_packet_encode(&disc, buf, sizeof(buf), &len), "encode stale disc");
      lb_bus_inject(g_bus, &a1, &ah, buf, len);
      step_with(h, pat(h, curframe(h)));
      step_with(c2, pat(c2, curframe(c2)));
      np_stats_t st3;
      np_session_get_stats(h->sess, &st3);
      CHECK((st3.players_connected & (1u << 1)) != 0,
            "stale DISCONNECT ignored (generation validated)");
   }

   /* (c) The new client's real inputs still flow. */
   warmup2(h, c2, 4 * D + 4);
   np_stats_t sth2;
   np_session_get_stats(h->sess, &sth2);
   uint32_t F2 = sth2.np_frame;
   np_session_begin_frame(h->sess, np_monotonic_us());
   uint32_t v2 = served(h, 1);
   np_session_submit_local_input(h->sess, pat(h, F2));
   np_session_end_frame(h->sess, np_monotonic_us());
   CHECK(v2 == pat(c2, F2 - D), "reused slot serves the new client's inputs");

   dev_destroy(h); dev_destroy(c1); dev_destroy(c2);
   lb_bus_destroy(g_bus); g_bus = NULL;
}

/* ------------------------------------------------------------------ */
/* 6. four slots + analog/button fidelity                              */
/* ------------------------------------------------------------------ */

static void test_four_slots_and_analog(void)
{
   g_bus = lb_bus_create();
   np_addr_t ah = LB_ADDR_HOST, a1 = LB_ADDR_C1, a2 = LB_ADDR_C2, a3 = LB_ADDR_C3;

   np_session_config_t hcfg = basecfg(NP_ROLE_HOST, ah);
   hcfg.transport = lb_endpoint_create(g_bus, ah, 0);
   npdev_t *h = mkdev(ah, 0x10000000u, hcfg);

   npdev_t *cs[3];
   np_addr_t adds[3] = { a1, a2, a3 };
   uint32_t bases[3] = { 0x20000000u, 0x40000000u, 0x60000000u };
   for (int i = 0; i < 3; ++i)
   {
      np_session_config_t cfg = basecfg(NP_ROLE_CLIENT, ah);
      cfg.transport = lb_endpoint_create(g_bus, adds[i], 0);
      cs[i] = mkdev(adds[i], bases[i], cfg);
      np_session_client_join(cs[i]->sess);
   }
   CHECK(h && cs[0] && cs[1] && cs[2], "four sessions created");

   np_session_host_start(h->sess);

   int running = 0;
   for (int i = 0; i < 40 && !running; ++i)
   {
      step_with(h, pat(h, curframe(h)));
      for (int k = 0; k < 3; ++k) step_with(cs[k], pat(cs[k], curframe(cs[k])));
      running = (np_session_state(h->sess) == NP_STATE_RUNNING &&
                 np_session_state(cs[0]->sess) == NP_STATE_RUNNING &&
                 np_session_state(cs[1]->sess) == NP_STATE_RUNNING &&
                 np_session_state(cs[2]->sess) == NP_STATE_RUNNING);
   }
   CHECK(running, "all four devices RUNNING");

   for (int i = 0; i < 4 * D + 8; ++i)
   {
      step_with(h, pat(h, curframe(h)));
      for (int k = 0; k < 3; ++k) step_with(cs[k], pat(cs[k], curframe(cs[k])));
   }

   /* Full-range fidelity: client 0 submits extreme 32-bit words (all buttons
    * set; every analog axis byte at 0x80 == -128). ALL devices step together
    * every round so the global frame numbering never diverges (a lone extra
    * step on one device would desync the frame counters). */
   const uint32_t special1 = 0xFFFFFFFFu;
   const uint32_t special2 = 0x80808080u;
   for (int i = 0; i < 2 * D + 2; ++i)
   {
      step_with(h, pat(h, curframe(h)));
      step_with(cs[0], i == 0 ? special1 : special2);
      for (int k = 1; k < 3; ++k) step_with(cs[k], pat(cs[k], curframe(cs[k])));
   }

   /* All remote slots serve exact patterns on the host. The pattern embeds
    * distinctive high bits (axes) and low bits (buttons), so an exact match
    * proves the full 32-bit controller word survived the wire. */
   uint32_t F = curframe(h);
   np_session_begin_frame(h->sess, np_monotonic_us());
   uint32_t v1 = served(h, 1), v2 = served(h, 2), v3 = served(h, 3);
   np_session_submit_local_input(h->sess, pat(h, F));
   np_session_end_frame(h->sess, np_monotonic_us());
   CHECK(v2 == pat(cs[1], F - D), "slot 2 exact pattern (32-bit fidelity)");
   CHECK(v3 == pat(cs[2], F - D), "slot 3 exact pattern (32-bit fidelity)");
   CHECK(v1 == pat(cs[0], F - D) || v1 == special2 || v1 == special1,
         "slot 1 serves client 0's state (special word or pattern)");

   /* Cross-relay: sync, then client 0 must serve the OTHER devices' inputs
    * under their slots (the host relays each INPUT to every other client). */
   for (int i = 0; i < 4 * D + 4; ++i)
   {
      step_with(h, pat(h, curframe(h)));
      for (int k = 0; k < 3; ++k) step_with(cs[k], pat(cs[k], curframe(cs[k])));
   }
   /* Slot map from client 0's view: slot 0 = host, slot 1 = client 0 itself
    * (local, not relayed), slot 2 = client 1, slot 3 = client 2. */
   uint32_t F1 = curframe(cs[0]);
   np_session_begin_frame(cs[0]->sess, np_monotonic_us());
   uint32_t r0 = served(cs[0], 0);
   uint32_t r2 = served(cs[0], 2);
   uint32_t r3 = served(cs[0], 3);
   np_session_submit_local_input(cs[0]->sess, pat(cs[0], F1));
   np_session_end_frame(cs[0]->sess, np_monotonic_us());
   CHECK(r0 == pat(h, F1 - D), "client 0 serves RELAYED host input (slot 0)");
   CHECK(r2 == pat(cs[1], F1 - D), "client 0 serves RELAYED client 1 input (slot 2)");
   CHECK(r3 == pat(cs[2], F1 - D), "client 0 serves RELAYED client 2 input (slot 3)");

   dev_destroy(h);
   for (int k = 0; k < 3; ++k) dev_destroy(cs[k]);
   lb_bus_destroy(g_bus); g_bus = NULL;
}

/* ------------------------------------------------------------------ */
/* 7. frame-counter wraparound (start near 2^32)                       */
/* ------------------------------------------------------------------ */

static void test_frame_wraparound(void)
{
   g_bus = lb_bus_create();
   np_addr_t ah = LB_ADDR_HOST, a1 = LB_ADDR_C1;

   np_session_config_t hcfg = basecfg(NP_ROLE_HOST, ah);
   hcfg.transport = lb_endpoint_create(g_bus, ah, 0);
   hcfg.start_frame = 0xFFFFFF00u; /* 256 frames before the wrap */
   npdev_t *h = mkdev(ah, 0x10000000u, hcfg);

   np_session_config_t ccfg = basecfg(NP_ROLE_CLIENT, ah);
   ccfg.transport = lb_endpoint_create(g_bus, a1, 0);
   npdev_t *c = mkdev(a1, 0x20000000u, ccfg);

   uint32_t frame = 0;
   CHECK(handshake2(h, c, &frame), "handshake near wrap");

   np_stats_t st;
   np_session_get_stats(h->sess, &st);
   /* start_frame = 0xFFFFFF00; the handshake advances it by only a few, so it
    * must still be in the high region just below the 2^32 boundary. */
   CHECK(st.np_frame >= 0xFFFFFE00u, "host starts near 2^32");

   /* Run 512 frames: crosses the 2^32 boundary. The counter is monotonic
    * (modulo 2^32), so the wrap is the single point where its raw unsigned
    * value decreases (0xFFFFFFFF -> 0x00000000). */
   int wrapped = 0;
   uint32_t prev = st.np_frame;
   for (int i = 0; i < 512; ++i)
   {
      step_with(h, pat(h, curframe(h)));
      step_with(c, pat(c, curframe(c)));
      np_session_get_stats(h->sess, &st);
      if (st.np_frame < prev)
         wrapped = 1;
      prev = st.np_frame;
   }
   CHECK(wrapped, "frame counter actually wrapped past 2^32");
   CHECK(np_session_state(h->sess) == NP_STATE_RUNNING, "host RUNNING across wrap");
   CHECK(np_session_state(c->sess) == NP_STATE_RUNNING, "client RUNNING across wrap");
   CHECK(st.degraded_frames == 0, "no degradation across wraparound");

   /* Serving still exact after the wrap. */
   uint32_t F = curframe(c);
   CHECK(NP_FRAME_LE(F, 0x00000200u), "frames are in the wrapped region");
   np_session_begin_frame(c->sess, np_monotonic_us());
   uint32_t v0 = served(c, 0);
   np_session_submit_local_input(c->sess, pat(c, F));
   np_session_end_frame(c->sess, np_monotonic_us());
   CHECK(v0 == (h->base | ((F - D) & 0x0FFFFFFFu)),
         "host input served correctly after wraparound");

   dev_destroy(h); dev_destroy(c);
   lb_bus_destroy(g_bus); g_bus = NULL;
}

/* ------------------------------------------------------------------ */
/* 8. host departure escalation to DESYNCED (never silent)              */
/* ------------------------------------------------------------------ */

static void test_host_departure_escalation(void)
{
   g_bus = lb_bus_create();
   np_addr_t ah = LB_ADDR_HOST, a1 = LB_ADDR_C1;

   np_session_config_t hcfg = basecfg(NP_ROLE_HOST, ah);
   hcfg.transport = lb_endpoint_create(g_bus, ah, 0);
   npdev_t *h = mkdev(ah, 0x10000000u, hcfg);

   np_session_config_t ccfg = basecfg(NP_ROLE_CLIENT, ah);
   ccfg.transport = lb_endpoint_create(g_bus, a1, 0);
   ccfg.host_lost_desync_us = 20000; /* 20 ms: fast escalation for tests */
   npdev_t *c = mkdev(a1, 0x20000000u, ccfg);

   uint32_t frame = 0;
   CHECK(handshake2(h, c, &frame), "handshake");
   warmup2(h, c, 4 * D + 4);

   np_session_close(h->sess, NP_DISC_USER);

   int escalated = 0;
   for (int i = 0; i < 300 && !escalated; ++i)
   {
      step_with(c, pat(c, curframe(c)));
      np_stats_t st;
      np_session_get_stats(c->sess, &st);
      if (st.state == NP_STATE_DESYNCED)
         escalated = 1;
      np_sleep_us(200); /* advance wall clock toward the 20 ms budget */
   }
   CHECK(escalated, "client escalated to DESYNCED after host loss");

   np_stats_t st;
   np_session_get_stats(c->sess, &st);
   CHECK(st.desynced == 1, "desynced flag set");
   uint32_t v = 0x1234;
   CHECK(!np_session_serve_input(c->sess, 1, &v),
         "DESYNCHED stops serving inputs (explicit, not silent)");

   char buf[256];
   np_session_status_string(c->sess, buf, sizeof(buf));
   CHECK(strstr(buf, "DESYNCHED") != NULL, "status string shows DESYNCHED");

   dev_destroy(h); dev_destroy(c);
   lb_bus_destroy(g_bus); g_bus = NULL;
}

/* ------------------------------------------------------------------ */
/* 9. repeated create/destroy without stale state                       */
/* ------------------------------------------------------------------ */

static void test_session_lifecycle_cycles(void)
{
   for (int cycle = 0; cycle < 25; ++cycle)
   {
      g_bus = lb_bus_create();
      np_addr_t ah = LB_ADDR_HOST, a1 = LB_ADDR_C1;

      np_session_config_t hcfg = basecfg(NP_ROLE_HOST, ah);
      hcfg.transport = lb_endpoint_create(g_bus, ah, 0);
      npdev_t *h = mkdev(ah, 0x10000000u, hcfg);

      np_session_config_t ccfg = basecfg(NP_ROLE_CLIENT, ah);
      ccfg.transport = lb_endpoint_create(g_bus, a1, 0);
      npdev_t *c = mkdev(a1, 0x20000000u, ccfg);

      uint32_t frame = 0;
      int ok = handshake2(h, c, &frame);
      warmup2(h, c, 4 * D + 4);

      CHECK(ok, "cycle handshake");
      np_stats_t st;
      np_session_get_stats(c->sess, &st);
      CHECK(st.degraded_frames == 0, "cycle clean run");
      CHECK(np_session_state(h->sess) == NP_STATE_RUNNING, "cycle host RUNNING");

      dev_destroy(h);
      dev_destroy(c);
      lb_bus_destroy(g_bus);
      g_bus = NULL;
   }

   /* A fresh session after many cycles must start from pristine state. */
   g_bus = lb_bus_create();
   np_addr_t ah = LB_ADDR_HOST;
   np_session_config_t hcfg = basecfg(NP_ROLE_HOST, ah);
   hcfg.transport = lb_endpoint_create(g_bus, ah, 0);
   npdev_t *h = mkdev(ah, 0x10000000u, hcfg);
   np_stats_t st0;
   np_session_get_stats(h->sess, &st0);
   CHECK(st0.state == NP_STATE_IDLE, "fresh session IDLE");
   CHECK(st0.np_frame == 0 && st0.degraded_frames == 0 &&
         st0.neutral_frames == 0 && st0.players_connected == 0,
         "fresh session has pristine stats");
   dev_destroy(h);
   lb_bus_destroy(g_bus); g_bus = NULL;
}

/* ------------------------------------------------------------------ */

int main(void)
{
   printf("=== netplay advanced unit tests ===\n");
   RUN(test_local_port_mapping);
   RUN(test_slow_peer_input_within_budget);
   RUN(test_stall_and_recovery);
   RUN(test_consecutive_loss);
   RUN(test_reordering_future_tag);
   RUN(test_slot_reuse_and_stale_packets);
   RUN(test_four_slots_and_analog);
   RUN(test_frame_wraparound);
   RUN(test_host_departure_escalation);
   RUN(test_session_lifecycle_cycles);
   printf("\n=== %d checks, %d failed ===\n", g_run, g_failed);
   printf(g_failed ? "TESTS FAILED\n" : "ALL TESTS PASSED\n");
   return g_failed ? 1 : 0;
}
