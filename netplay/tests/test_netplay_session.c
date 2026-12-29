/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64Plus-Next - tests/test_netplay_session.c                       *
 *   Unit tests: netplay session state machine + input synchronization.     *
 *                                                                         *
 *   Runs over the in-memory loopback bus transport with deterministic       *
 *   loss/reorder injection and short (compile-time overridden) timeouts.    *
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
   fprintf(stderr, "  FAIL [%s] %s (line %d): %s\n", g_test, #cond, __LINE__, msg); } } while (0)

#define RUN(fn) do { g_test = #fn; printf("[RUN ] %s\n", #fn); fn(); } while (0)

/* --- test fixtures -------------------------------------------------------- */

#define TEST_DELAY 2   /* delay frames D used by most tests */

typedef struct {
   np_session_t   *sess;
   np_transport_t *transport;
   np_addr_t       addr;
   uint32_t        base;      /* input pattern base for this device */
   int             is_host;
   int             used;
} device_t;

static lb_bus_t  *g_bus;
static device_t   g_dev[5];   /* host + up to 4 clients */
static int        g_dev_count;
static int64_t    g_grace_override_us = 0; /* tests may raise the grace period */

static np_compat_t make_compat(uint8_t seed, uint32_t build)
{
   np_compat_t c;
   memset(&c, 0, sizeof(c));
   memset(c.md5, seed, 16);
   c.core_build_hash = build;
   c.proto_version = NP_PROTOCOL_VERSION;
   return c;
}

static const uint32_t TEST_BUILD = 0xABCDEF01u;

static device_t *device_create(int idx, np_role_t role, np_addr_t addr,
                               np_compat_t compat, int multicast,
                               int use_discovery, np_addr_t host_addr,
                               int have_host_addr)
{
   device_t *d = &g_dev[idx];
   memset(d, 0, sizeof(*d));
   d->addr = addr;
   d->is_host = (role == NP_ROLE_HOST);
   d->base = (role == NP_ROLE_HOST) ? 0x10000000u : 0x20000000u + (uint32_t)idx * 0x01000000u;
   d->transport = lb_endpoint_create(g_bus, addr, multicast);
   if (!d->transport)
      return NULL;

   np_session_config_t cfg;
   memset(&cfg, 0, sizeof(cfg));
   cfg.role = role;
   cfg.port = NP_DEFAULT_PORT;
   cfg.host_addr = host_addr;
   cfg.have_host_addr = have_host_addr;
   cfg.use_discovery = use_discovery;
   cfg.delay_frames = TEST_DELAY;
   cfg.max_stall_us = 2000;      /* short bounded wait for tests */
   cfg.grace_us = g_grace_override_us > 0 ? g_grace_override_us : 1;
   cfg.compat = compat;
   snprintf(cfg.player_name, sizeof(cfg.player_name), "dev%d", idx);
   cfg.transport = d->transport;
   cfg.log = NULL;                 /* silent by default */
   cfg.log_ctx = NULL;

   d->sess = np_session_create(&cfg);
   if (!d->sess)
      return NULL;
   d->used = 1;
   if (g_dev_count <= idx)
      g_dev_count = idx + 1;
   return d;
}

static void devices_reset(void)
{
   g_grace_override_us = 0;
   for (int i = 0; i < 5; ++i)
   {
      if (g_dev[i].sess)
      {
         np_session_destroy(g_dev[i].sess); /* owns + destroys transport */
         memset(&g_dev[i], 0, sizeof(g_dev[i]));
      }
   }
   g_dev_count = 0;
   if (g_bus) { lb_bus_destroy(g_bus); g_bus = NULL; }
   g_bus = lb_bus_create();
}

/* Capture this device's input value for the current frame. */
static uint32_t device_input(const device_t *d, uint32_t round)
{
   return d->base | (round & 0x0FFFFFFFu);
}

/* Drive one synchronized round: every device executes exactly one frame. */
static void drive_round(device_t **devs, int n, uint32_t round, int sleep_us)
{
   for (int i = 0; i < n; ++i)
   {
      device_t *d = devs[i];
      if (!d || !d->sess)
         continue;
      int64_t now = np_monotonic_us();
      np_session_begin_frame(d->sess, now);
      np_session_submit_local_input(d->sess, device_input(d, round));
      np_session_end_frame(d->sess, np_monotonic_us());
      if (sleep_us > 0)
         np_sleep_us(sleep_us);
   }
}

static void drive_rounds(device_t **devs, int n, uint32_t *round, int count,
                         int sleep_us)
{
   for (int k = 0; k < count; ++k)
      drive_round(devs, n, (*round)++, sleep_us);
}

/* Complete handshake for host + one client; returns both RUNNING. */
static int handshake(device_t *host, device_t *client, int max_rounds,
                     uint32_t *round)
{
   np_session_host_start(host->sess);
   np_session_client_join(client->sess);
   /* Let the host's 1 us grace period elapse before the first end_frame so
    * lockstep always begins on round 0. A sub-microsecond first round can
    * otherwise leave the host in HOSTING for one extra round, shifting every
    * value<->tag pairing by one frame and breaking value-based expectations
    * (observed on a CI runner: h0=1 -> test_late_join_symmetry serve check
    * off by exactly one in both slots). */
   np_sleep_us(1000);
   device_t *devs[2] = { host, client };
   for (int i = 0; i < max_rounds; ++i)
   {
      drive_round(devs, 2, (*round)++, 0);
      if (np_session_state(host->sess) == NP_STATE_RUNNING &&
          np_session_state(client->sess) == NP_STATE_RUNNING)
         return 1;
   }
   return 0;
}

/* --- tests ----------------------------------------------------------------- */

static void test_handshake_and_slots(void)
{
   devices_reset();
   np_compat_t compat = make_compat(0xAA, TEST_BUILD);

   device_t *host = device_create(0, NP_ROLE_HOST, LB_ADDR_HOST, compat, 1, 0,
                                  LB_ADDR_HOST, 0);
   device_t *client = device_create(1, NP_ROLE_CLIENT, LB_ADDR_C1, compat, 0, 0,
                                    LB_ADDR_HOST, 1);
   CHECK(host && client, "devices created");

   uint32_t round = 0;
   CHECK(handshake(host, client, 20, &round), "handshake completes");
   CHECK(np_session_local_slot(host->sess) == 0, "host gets slot 0");
   CHECK(np_session_local_slot(client->sess) == 1, "client gets slot 1");

   np_stats_t st;
   np_session_get_stats(host->sess, &st);
   CHECK(st.players_connected & (1u << 1), "host sees client connected");
   np_session_get_stats(client->sess, &st);
   CHECK(st.host_reachable, "client sees host reachable");
   CHECK(st.session_id != 0, "session id assigned");

   devices_reset();
}

static void test_reject_rom_mismatch(void)
{
   devices_reset();
   np_compat_t host_c = make_compat(0xAA, TEST_BUILD);
   np_compat_t bad_c  = make_compat(0xBB, TEST_BUILD); /* different ROM */

   device_t *host = device_create(0, NP_ROLE_HOST, LB_ADDR_HOST, host_c, 0, 0,
                                  LB_ADDR_HOST, 0);
   device_t *client = device_create(1, NP_ROLE_CLIENT, LB_ADDR_C1, bad_c, 0, 0,
                                    LB_ADDR_HOST, 1);

   np_session_host_start(host->sess);
   np_session_client_join(client->sess);
   device_t *devs[2] = { host, client };
   uint32_t round = 0;
   drive_rounds(devs, 2, &round, 10, 0);

   CHECK(np_session_state(client->sess) == NP_STATE_FAILED, "client FAILED");
   np_stats_t st;
   np_session_get_stats(client->sess, &st);
   CHECK(st.last_reject_reason == NP_REJECT_ROM_MISMATCH, "ROM mismatch reason");
   CHECK(np_session_state(host->sess) == NP_STATE_HOSTING ||
         np_session_state(host->sess) == NP_STATE_RUNNING,
         "host unaffected by rejection");

   devices_reset();
}

static void test_reject_core_mismatch(void)
{
   devices_reset();
   np_compat_t host_c = make_compat(0xAA, TEST_BUILD);
   np_compat_t bad_c  = make_compat(0xAA, TEST_BUILD + 1); /* different build */

   device_t *host = device_create(0, NP_ROLE_HOST, LB_ADDR_HOST, host_c, 0, 0,
                                  LB_ADDR_HOST, 0);
   device_t *client = device_create(1, NP_ROLE_CLIENT, LB_ADDR_C1, bad_c, 0, 0,
                                    LB_ADDR_HOST, 1);

   np_session_host_start(host->sess);
   np_session_client_join(client->sess);
   device_t *devs[2] = { host, client };
   uint32_t round = 0;
   drive_rounds(devs, 2, &round, 10, 0);

   CHECK(np_session_state(client->sess) == NP_STATE_FAILED, "client FAILED");
   np_stats_t st;
   np_session_get_stats(client->sess, &st);
   CHECK(st.last_reject_reason == NP_REJECT_CORE_MISMATCH, "core mismatch reason");

   devices_reset();
}

static void test_reject_session_full(void)
{
   devices_reset();
   np_compat_t compat = make_compat(0xAA, TEST_BUILD);

   device_t *host = device_create(0, NP_ROLE_HOST, LB_ADDR_HOST, compat, 0, 0,
                                  LB_ADDR_HOST, 0);
   device_t *c1 = device_create(1, NP_ROLE_CLIENT, LB_ADDR_C1, compat, 0, 0, LB_ADDR_HOST, 1);
   device_t *c2 = device_create(2, NP_ROLE_CLIENT, LB_ADDR_C2, compat, 0, 0, LB_ADDR_HOST, 1);
   device_t *c3 = device_create(3, NP_ROLE_CLIENT, LB_ADDR_C3, compat, 0, 0, LB_ADDR_HOST, 1);
   np_addr_t extra_addr = { 0x0A000009u, 29999 };
   device_t *c4 = device_create(4, NP_ROLE_CLIENT, extra_addr, compat, 0, 0, LB_ADDR_HOST, 1);

   np_session_host_start(host->sess);
   np_session_client_join(c1->sess);
   np_session_client_join(c2->sess);
   np_session_client_join(c3->sess);
   np_session_client_join(c4->sess);

   device_t *devs[5] = { host, c1, c2, c3, c4 };
   uint32_t round = 0;
   drive_rounds(devs, 5, &round, 30, 0);

   CHECK(np_session_state(c1->sess) == NP_STATE_RUNNING, "c1 running");
   CHECK(np_session_state(c2->sess) == NP_STATE_RUNNING, "c2 running");
   CHECK(np_session_state(c3->sess) == NP_STATE_RUNNING, "c3 running");
   CHECK(np_session_state(c4->sess) == NP_STATE_FAILED, "4th client rejected (full)");
   np_stats_t st;
   np_session_get_stats(c4->sess, &st);
   CHECK(st.last_reject_reason == NP_REJECT_SESSION_FULL, "full reason");

   np_session_get_stats(host->sess, &st);
   CHECK((st.players_connected & 0x0Eu) == 0x0Eu, "host sees 3 clients");

   devices_reset();
}

static void test_serve_input_inactive_before_running(void)
{
   devices_reset();
   np_compat_t compat = make_compat(0xAA, TEST_BUILD);

   device_t *host = device_create(0, NP_ROLE_HOST, LB_ADDR_HOST, compat, 0, 0,
                                  LB_ADDR_HOST, 0);
   device_t *client = device_create(1, NP_ROLE_CLIENT, LB_ADDR_C1, compat, 0, 0,
                                    LB_ADDR_HOST, 1);

   np_session_host_start(host->sess);
   np_session_client_join(client->sess);

   uint32_t buttons = 0xDEAD;
   CHECK(!np_session_serve_input(host->sess, 0, &buttons), "host not RUNNING yet");
   CHECK(!np_session_serve_input(client->sess, 1, &buttons), "client not RUNNING yet");
   CHECK(!np_session_governs_port(client->sess, 1), "governs_port false");

   uint32_t round = 0;
   handshake(host, client, 20, &round);
   CHECK(np_session_serve_input(host->sess, 0, &buttons), "host RUNNING serves");
   CHECK(!np_session_serve_input(host->sess, 9, &buttons), "invalid port rejected");

   devices_reset();
}

static void test_input_sync_delayed_serving(void)
{
   devices_reset();
   np_compat_t compat = make_compat(0xAA, TEST_BUILD);

   device_t *host = device_create(0, NP_ROLE_HOST, LB_ADDR_HOST, compat, 0, 0,
                                  LB_ADDR_HOST, 0);
   device_t *client = device_create(1, NP_ROLE_CLIENT, LB_ADDR_C1, compat, 0, 0,
                                    LB_ADDR_HOST, 1);

   uint32_t round = 0;
   CHECK(handshake(host, client, 20, &round), "handshake");

   const uint32_t D = TEST_DELAY;
   device_t *devs[2] = { host, client };

   /* Warm up: run 3*D + 6 rounds so delayed inputs are in flight. */
   drive_rounds(devs, 2, &round, 3 * D + 6, 0);

   /* At the next round F: every device must serve the input captured at
    * frame F-D by each slot (its own delayed snapshot / peer's tagged
    * input). */
   uint32_t F = round;
   for (int i = 0; i < 2; ++i)
   {
      np_session_begin_frame(devs[i]->sess, np_monotonic_us());
      np_session_submit_local_input(devs[i]->sess, device_input(devs[i], F));

      uint32_t own = 0, other = 0;
      CHECK(np_session_serve_input(devs[i]->sess, devs[i]->is_host ? 0 : 1, &own),
            "own slot served");
      CHECK(own == (devs[i]->base | ((F - D) & 0x0FFFFFFFu)),
            "own slot serves input captured D frames ago");

      int other_slot = devs[i]->is_host ? 1 : 0;
      uint32_t other_base = devs[i]->is_host ? client->base : host->base;
      CHECK(np_session_serve_input(devs[i]->sess, other_slot, &other),
            "peer slot served");
      CHECK(other == (other_base | ((F - D) & 0x0FFFFFFFu)),
            "peer slot serves peer input tagged F (captured at F-D)");

      np_session_end_frame(devs[i]->sess, np_monotonic_us());
      round++;
   }

   devices_reset();
}

static void test_packet_loss_neutral_fallback(void)
{
   devices_reset();
   np_compat_t compat = make_compat(0xAA, TEST_BUILD);

   device_t *host = device_create(0, NP_ROLE_HOST, LB_ADDR_HOST, compat, 0, 0,
                                  LB_ADDR_HOST, 0);
   device_t *client = device_create(1, NP_ROLE_CLIENT, LB_ADDR_C1, compat, 0, 0,
                                    LB_ADDR_HOST, 1);

   uint32_t round = 0;
   CHECK(handshake(host, client, 20, &round), "handshake");
   const uint32_t D = TEST_DELAY;
   device_t *devs[2] = { host, client };
   drive_rounds(devs, 2, &round, 2 * D + 4, 0);

   /* Drop the client's next sent packet (its INPUT flush for tag F0+D). */
   uint32_t F0 = round;
   unsigned dropped_before = lb_bus_dropped_count(g_bus);

   /* host round F0 */
   np_session_begin_frame(host->sess, np_monotonic_us());
   np_session_submit_local_input(host->sess, device_input(host, F0));
   np_session_end_frame(host->sess, np_monotonic_us());
   round++;

   /* client round F0 with its INPUT dropped */
   lb_bus_drop_next(g_bus, 1u << 1, 1); /* endpoint slot 1 = client */
   np_session_begin_frame(client->sess, np_monotonic_us());
   np_session_submit_local_input(client->sess, device_input(client, F0));
   np_session_end_frame(client->sess, np_monotonic_us());
   round++;
   CHECK(lb_bus_dropped_count(g_bus) == dropped_before + 1, "one packet dropped");

   /* Run to host frame F0+D: its begin_frame must wait (budget) then fall
    * back to NEUTRAL for slot 1 and count a degraded frame. */
   np_stats_t st0;
   np_session_get_stats(host->sess, &st0);
   uint64_t degraded_before = st0.degraded_frames;

   uint32_t served_at_loss = 0xFFFFFFFFu;
   for (uint32_t F = F0 + 1; F <= F0 + D; ++F)
   {
      /* host */
      np_session_begin_frame(host->sess, np_monotonic_us());
      np_session_submit_local_input(host->sess, device_input(host, F));
      if (F == F0 + D)
         np_session_serve_input(host->sess, 1, &served_at_loss);
      np_session_end_frame(host->sess, np_monotonic_us());
      /* client */
      np_session_begin_frame(client->sess, np_monotonic_us());
      np_session_submit_local_input(client->sess, device_input(client, F));
      np_session_end_frame(client->sess, np_monotonic_us());
      round++;
   }

   CHECK(served_at_loss == 0, "lost input falls back to NEUTRAL (0)");
   np_stats_t st1;
   np_session_get_stats(host->sess, &st1);
   CHECK(st1.degraded_frames == degraded_before + 1, "exactly one degraded frame");
   CHECK(np_session_state(host->sess) == NP_STATE_RUNNING, "session still healthy");

   /* Recovery: the following frames serve correct values again. */
   uint32_t F = F0 + D + 1;
   np_session_begin_frame(host->sess, np_monotonic_us());
   np_session_submit_local_input(host->sess, device_input(host, F));
   uint32_t served = 0;
   np_session_serve_input(host->sess, 1, &served);
   np_session_end_frame(host->sess, np_monotonic_us());
   CHECK(served == (client->base | ((F - D) & 0x0FFFFFFFu)),
         "recovery: correct value served after loss");

   devices_reset();
}

static void test_reorder_buffering(void)
{
   devices_reset();
   np_compat_t compat = make_compat(0xAA, TEST_BUILD);

   device_t *host = device_create(0, NP_ROLE_HOST, LB_ADDR_HOST, compat, 0, 0,
                                  LB_ADDR_HOST, 0);
   device_t *client = device_create(1, NP_ROLE_CLIENT, LB_ADDR_C1, compat, 0, 0,
                                    LB_ADDR_HOST, 1);

   uint32_t round = 0;
   CHECK(handshake(host, client, 20, &round), "handshake");
   const uint32_t D = TEST_DELAY;
   device_t *devs[2] = { host, client };
   drive_rounds(devs, 2, &round, 2 * D + 2, 0);

   /* Hold the client's packets: INPUT(F0+D)=A and INPUT(F0+1+D)=B get held. */
   uint32_t F0 = round;
   lb_bus_hold(g_bus, 1, 1);

   /* round F0: host serves normally; client's A held */
   drive_round(devs, 2, round++, 0);
   /* round F0+1: client's B held */
   drive_round(devs, 2, round++, 0);

   /* round F0+D (=F0+2 with D=2): host needs A but it is held -> neutral. */
   np_stats_t st0;
   np_session_get_stats(host->sess, &st0);
   uint64_t degraded_before = st0.degraded_frames;

   uint32_t served_at_late = 0xFFFFFFFFu;
   np_session_begin_frame(host->sess, np_monotonic_us());
   np_session_submit_local_input(host->sess, device_input(host, F0 + D));
   if (F0 + D == F0 + 2) /* D == 2 in this test */
      np_session_serve_input(host->sess, 1, &served_at_late);
   np_session_end_frame(host->sess, np_monotonic_us());
   round++;

   /* Now release: A then B arrive late (after the host passed frame F0+D). */
   lb_bus_hold(g_bus, 1, 0);
   lb_bus_release(g_bus);

   np_stats_t st1;
   np_session_get_stats(host->sess, &st1);
   CHECK(st1.degraded_frames == degraded_before + 1,
         "exactly one degraded frame for the late input");
   if (D == 2)
      CHECK(served_at_late == 0, "late input frame served as NEUTRAL, not misapplied");

   /* Subsequent frames must be correct: B (tag F0+1+D) is buffered and
    * served at the right frame; no corruption from the late A. */
   uint32_t Fcheck = F0 + 1 + D;
   /* run host+client up to Fcheck-1 */
   while (round < Fcheck)
      drive_round(devs, 2, round++, 0);
   np_session_begin_frame(host->sess, np_monotonic_us());
   np_session_submit_local_input(host->sess, device_input(host, Fcheck));
   uint32_t served = 0;
   np_session_serve_input(host->sess, 1, &served);
   np_session_end_frame(host->sess, np_monotonic_us());
   CHECK(served == (client->base | ((Fcheck - D) & 0x0FFFFFFFu)),
         "frame after reordering serves the correct value");

   devices_reset();
}

static void test_late_join_symmetry(void)
{
   devices_reset();
   np_compat_t compat = make_compat(0xAA, TEST_BUILD);

   device_t *host = device_create(0, NP_ROLE_HOST, LB_ADDR_HOST, compat, 0, 0,
                                  LB_ADDR_HOST, 0);
   device_t *c1 = device_create(1, NP_ROLE_CLIENT, LB_ADDR_C1, compat, 0, 0,
                                LB_ADDR_HOST, 1);

   uint32_t round = 0;
   CHECK(handshake(host, c1, 20, &round), "host+c1 handshake");
   device_t *devs2[2] = { host, c1 };
   drive_rounds(devs2, 2, &round, 20, 0); /* run to frame ~20+ */

   /* Late joiner. */
   device_t *c2 = device_create(2, NP_ROLE_CLIENT, LB_ADDR_C2, compat, 0, 0,
                                LB_ADDR_HOST, 1);
   np_session_client_join(c2->sess);

   device_t *devs3[3] = { host, c1, c2 };
   drive_rounds(devs3, 3, &round, 3 * TEST_DELAY + 10, 0);

   CHECK(np_session_state(c2->sess) == NP_STATE_RUNNING, "late joiner RUNNING");
   CHECK(np_session_local_slot(c2->sess) == 2, "late joiner slot 2");

   np_stats_t st;
   np_session_get_stats(host->sess, &st);
   CHECK((st.players_connected & 0x06u) == 0x06u, "host sees both clients");
   CHECK(st.degraded_frames == 0, "host: no degraded frames (symmetric neutral window)");
   np_session_get_stats(c2->sess, &st);
   CHECK(st.degraded_frames == 0, "late joiner: no degraded frames");
   CHECK(st.neutral_frames >= TEST_DELAY, "late joiner used the neutral startup window");

   /* Frames stay in lockstep across all three devices. */
   np_stats_t sh, s1, s2;
   np_session_get_stats(host->sess, &sh);
   np_session_get_stats(c1->sess, &s1);
   np_session_get_stats(c2->sess, &s2);
   CHECK(sh.np_frame == s1.np_frame && s1.np_frame == s2.np_frame,
         "all devices share the same frame number");

   /* After warmup the late joiner receives real (relayed) peer inputs.
    * Use the ACTUAL netplay frame from stats (round bookkeeping and frame
    * numbering differ by the handshake/join offsets). */
   np_stats_t stc2;
   np_session_get_stats(c2->sess, &stc2);
   uint32_t F = stc2.np_frame;
   CHECK(np_session_state(c2->sess) == NP_STATE_RUNNING,
         "late joiner still RUNNING at final serve check");
   np_session_begin_frame(c2->sess, np_monotonic_us());
   np_session_submit_local_input(c2->sess, device_input(c2, F));
   uint32_t v0 = 0xDEADBEEFu, v1 = 0xDEADBEEFu;
   bool srv0 = np_session_serve_input(c2->sess, 0, &v0);
   bool srv1 = np_session_serve_input(c2->sess, 1, &v1);
   np_session_end_frame(c2->sess, np_monotonic_us());
   /* Value<->tag alignment: host/c1 queue their input tagged
    * (round - h0) + D, where h0 is how many rounds the host spent in HOSTING
    * before lockstep (0 when the grace period elapses on round 0, which the
    * handshake now guarantees). Derive h0 from the stats instead of assuming
    * it, so the expectation stays exact under any runner timing: the value
    * living in tag F is F - D + h0. */
   np_stats_t sthf;
   np_session_get_stats(host->sess, &sthf);
   int32_t h0 = (int32_t)(round - sthf.np_frame);
   uint32_t exp0 = host->base | ((F - TEST_DELAY + (uint32_t)h0) & 0x0FFFFFFFu);
   uint32_t exp1 = c1->base | ((F - TEST_DELAY + (uint32_t)h0) & 0x0FFFFFFFu);
   if (v0 != exp0 || v1 != exp1)
   {
      /* Self-describing failure dump: state, serve returns, actual vs
       * expected, and the counters that reveal WHICH path produced the
       * value (neutral fallback vs stale ring vs state transition). */
      np_stats_t sta2;
      np_session_get_stats(c2->sess, &sta2);
      np_stats_t stah;
      np_session_get_stats(host->sess, &stah);
      np_stats_t sta1;
      np_session_get_stats(c1->sess, &sta1);
      fprintf(stderr,
              "  DIAG [test_late_join_symmetry] serve values (line %d):\n"
              "    c2 state=%s serve0=%d serve1=%d F=%u\n"
              "    v0=%08X exp0=%08X | v1=%08X exp1=%08X\n"
              "    c2: frame=%u degraded=%llu neutral=%llu self_neutral=%llu late_deg=%llu desynced=%d host_reach=%d\n"
              "    host: frame=%u degraded=%llu | c1: frame=%u degraded=%llu neutral=%llu\n",
              __LINE__, np_state_name(np_session_state(c2->sess)),
              (int)srv0, (int)srv1, (unsigned)F,
              (unsigned)v0, (unsigned)exp0, (unsigned)v1, (unsigned)exp1,
              (unsigned)sta2.np_frame,
              (unsigned long long)sta2.degraded_frames,
              (unsigned long long)sta2.neutral_frames,
              (unsigned long long)sta2.self_neutral_frames,
              (unsigned long long)sta2.late_degrade_events,
              sta2.desynced, sta2.host_reachable,
              (unsigned)stah.np_frame,
              (unsigned long long)stah.degraded_frames,
              (unsigned)sta1.np_frame,
              (unsigned long long)sta1.degraded_frames,
              (unsigned long long)sta1.neutral_frames);
   }
   CHECK(v0 == exp0, "late joiner serves host input after warmup");
   CHECK(v1 == exp1, "late joiner serves RELAYED client1 input after warmup");

   devices_reset();
}

/* Regression (late-join neutral window): a RUNNING client learns of a late
 * joiner ONLY through the periodic SYNC. handle_sync must anchor the joiner's
 * joined_at_frame to the client's current frame, exactly as the host does when
 * it welcomes the player. Otherwise the client's warmup window
 * (T < joined_at_frame + D + 1) collapses to nothing: the client enters the
 * bounded-wait path for a joiner that has not produced its first input yet,
 * times out, and emits a DEGRADE for a frame the host already neutralized via
 * its own warmup window -- desyncing the host on a false "diverged history"
 * (observed as a load-sensitive flake in test_late_join_symmetry).
 *
 * This test holds the joiner's INPUT so it genuinely cannot feed the session,
 * lets an existing client learn of it via SYNC, and asserts the client applies
 * the neutral window (no degraded frame, no desync) instead of waiting the
 * joiner out. Deterministic: the hold removes all timing dependence. */
static void test_late_join_client_window(void)
{
   devices_reset();
   np_compat_t compat = make_compat(0xAA, TEST_BUILD);

   device_t *host = device_create(0, NP_ROLE_HOST, LB_ADDR_HOST, compat, 0, 0,
                                  LB_ADDR_HOST, 0);
   device_t *c1 = device_create(1, NP_ROLE_CLIENT, LB_ADDR_C1, compat, 0, 0,
                                 LB_ADDR_HOST, 1);

   uint32_t round = 0;
   CHECK(handshake(host, c1, 20, &round), "host+c1 handshake");
   device_t *devs2[2] = { host, c1 };
   drive_rounds(devs2, 2, &round, 20, 0); /* run to frame ~20+ */

   np_stats_t st0;
   np_session_get_stats(c1->sess, &st0);
   const uint64_t deg_before = st0.degraded_frames;

   /* Late joiner whose INPUT is held: it joins and reaches RUNNING but cannot
    * feed host/c1 while the hold is up. c2's bus slot is 2 (creation order). */
   device_t *c2 = device_create(2, NP_ROLE_CLIENT, LB_ADDR_C2, compat, 0, 0,
                                 LB_ADDR_HOST, 1);
   np_session_client_join(c2->sess);
   lb_bus_hold(g_bus, 2, 1);

   /* Pace the rounds so the host broadcasts SYNC promptly; c1 learns of c2. */
   device_t *devs3[3] = { host, c1, c2 };
   int learned = 0;
   for (int k = 0; k < 30 && !learned; ++k)
   {
      drive_round(devs3, 3, round++, 2000);
      np_stats_t s1;
      np_session_get_stats(c1->sess, &s1);
      if (s1.players_connected & (1u << 2))
         learned = 1;
   }
   CHECK(learned, "c1 learned of the late joiner via SYNC");

   /* c1 now knows c2 but c2's input is held: the warmup window must make c1
    * NEUTRALIZE c2's slot, not wait it out and degrade. */
   np_stats_t stA;
   np_session_get_stats(c1->sess, &stA);
   CHECK(stA.degraded_frames == deg_before,
         "c1 applied the neutral window (no spurious degrade of the joiner)");
   CHECK(np_session_state(c1->sess) == NP_STATE_RUNNING, "c1 still RUNNING");

   /* One more frame: covers the case where c1 learned during end_frame (its
    * first wait-for-joiner resolve lands on the next frame), and gives the
    * host a chance to process any (buggy) DEGRADE and desync. */
   drive_round(devs3, 3, round++, 2000);
   np_stats_t stB;
   np_session_get_stats(c1->sess, &stB);
   CHECK(stB.degraded_frames == deg_before,
         "c1 still inside the neutral window on the following frame");
   np_stats_t stH;
   np_session_get_stats(host->sess, &stH);
   CHECK(!stH.desynced, "host did not desync on a false diverged history");
   CHECK(np_session_state(host->sess) == NP_STATE_RUNNING, "host still RUNNING");

   /* Release the joiner: once its input flows the session must stay healthy. */
   lb_bus_hold(g_bus, 2, 0);
   lb_bus_release(g_bus);
   drive_rounds(devs3, 3, &round, 6, 0);
   np_session_get_stats(host->sess, &stH);
   CHECK(!stH.desynced, "host healthy after the joiner starts feeding input");
   CHECK(np_session_state(c2->sess) == NP_STATE_RUNNING, "joiner still RUNNING");

   devices_reset();
}

/* --- adversarial source-binding tests (audit F1/F2) ---------------------- */

/* Encode + inject one raw datagram from `src` into `to`'s receive queue. */
static void inject_packet(device_t *to, const np_addr_t *src,
                          const np_packet_t *pkt)
{
   uint8_t buf[NP_MAX_PACKET];
   size_t len = 0;
   if (np_packet_encode(pkt, buf, sizeof(buf), &len))
      lb_bus_inject(g_bus, src, &to->addr, buf, len);
}

/* Drive paced rounds until c1's roster (via the host's periodic SYNC) shows
 * the late joiner c2. SYNC fires on a real-time interval, so unpaced rounds
 * can complete before any SYNC is emitted - the client must have LEARNED of
 * c2 before tests that depend on c1 accepting c2's relayed inputs. */
static int wait_c1_learns_c2(device_t *c1, device_t **devs, uint32_t *round,
                             int max_rounds)
{
   for (int k = 0; k < max_rounds; ++k)
   {
      drive_round(devs, 3, (*round)++, 2000); /* 2 ms per device: SYNCs fire */
      np_stats_t s;
      np_session_get_stats(c1->sess, &s);
      if (s.players_connected & (1u << 2))
         return 1;
   }
   return 0;
}

static void test_sync_source_binding(void)
{
   devices_reset();
   np_compat_t compat = make_compat(0xAA, TEST_BUILD);

   device_t *host = device_create(0, NP_ROLE_HOST, LB_ADDR_HOST, compat, 0, 0,
                                  LB_ADDR_HOST, 0);
   device_t *c1 = device_create(1, NP_ROLE_CLIENT, LB_ADDR_C1, compat, 0, 0,
                                 LB_ADDR_HOST, 1);
   device_t *c2 = device_create(2, NP_ROLE_CLIENT, LB_ADDR_C2, compat, 0, 0,
                                 LB_ADDR_HOST, 1);

   uint32_t round = 0;
   CHECK(handshake(host, c1, 20, &round), "host+c1 handshake");
   device_t *devs2[2] = { host, c1 };
   drive_rounds(devs2, 2, &round, 20, 0);
   np_session_client_join(c2->sess);
   device_t *devs3[3] = { host, c1, c2 };
   CHECK(wait_c1_learns_c2(c1, devs3, &round, 30),
         "c1 learned of the late joiner via SYNC");
   drive_rounds(devs3, 3, &round, 3 * TEST_DELAY + 10, 0);

   np_stats_t st;
   np_session_get_stats(c1->sess, &st);
   CHECK(np_session_state(c1->sess) == NP_STATE_RUNNING,
         "c1 RUNNING before the attack");

   /* Malicious SYNC: wildly divergent host_frame + progress/generation
    * markers. Injected from a peer address (c2) and from an unregistered
    * address (c3). Both must be ignored: SYNC is host-originated. */
   np_sync_slot_t evil[NP_MAX_PLAYERS];
   memset(evil, 0, sizeof(evil));
   evil[1].connected = 1;
   evil[2].connected = 1;
   evil[2].generation = 77;
   evil[2].peer_current_frame = 999999;
   np_packet_t pkt;
   CHECK(np_pack_sync(&pkt, st.session_id, st.np_frame + 5000, evil),
         "pack evil sync");
   inject_packet(c1, &LB_ADDR_C2, &pkt);
   inject_packet(c1, &LB_ADDR_C3, &pkt);

   np_session_begin_frame(c1->sess, np_monotonic_us());
   np_session_end_frame(c1->sess, np_monotonic_us());
   round++;

   np_stats_t st2;
   np_session_get_stats(c1->sess, &st2);
   CHECK(np_session_state(c1->sess) == NP_STATE_RUNNING,
         "c1 ignores SYNC from non-host sources");
   CHECK(!st2.desynced, "c1 did not desync on spoofed divergence");
   CHECK(st2.peer_progress_frame[2] != 999999,
         "spoofed SYNC did not rewrite peer progress");
   CHECK(st2.slot_generation[2] != 77,
         "spoofed SYNC did not rewrite peer generation");

   /* Legit control: same shape from the HOST address must be processed
    * (progress marker becomes visible) without any desync. */
   np_sync_slot_t good[NP_MAX_PLAYERS];
   memset(good, 0, sizeof(good));
   good[1].connected = 1;   /* mirror the host's real roster (self bit) */
   good[1].generation = st2.slot_generation[1];
   good[2].connected = 1;
   good[2].generation = st2.slot_generation[2];
   good[2].peer_current_frame = 424242;
   np_packet_t gpkt;
   CHECK(np_pack_sync(&gpkt, st2.session_id, st2.np_frame, good),
         "pack legit sync");
   inject_packet(c1, &LB_ADDR_HOST, &gpkt);
   np_session_begin_frame(c1->sess, np_monotonic_us());
   np_session_end_frame(c1->sess, np_monotonic_us());
   round++;
   np_stats_t st3;
   np_session_get_stats(c1->sess, &st3);
   CHECK(st3.peer_progress_frame[2] == 424242,
         "legit host SYNC is processed (binding accepts the host)");
   CHECK(!st3.desynced && np_session_state(c1->sess) == NP_STATE_RUNNING,
         "c1 healthy after legit SYNC");

   devices_reset();
}

static void test_degrade_source_binding(void)
{
   devices_reset();
   np_compat_t compat = make_compat(0xAA, TEST_BUILD);

   device_t *host = device_create(0, NP_ROLE_HOST, LB_ADDR_HOST, compat, 0, 0,
                                  LB_ADDR_HOST, 0);
   device_t *c1 = device_create(1, NP_ROLE_CLIENT, LB_ADDR_C1, compat, 0, 0,
                                 LB_ADDR_HOST, 1);
   device_t *c2 = device_create(2, NP_ROLE_CLIENT, LB_ADDR_C2, compat, 0, 0,
                                 LB_ADDR_HOST, 1);

   uint32_t round = 0;
   CHECK(handshake(host, c1, 20, &round), "host+c1 handshake");
   device_t *devs2[2] = { host, c1 };
   drive_rounds(devs2, 2, &round, 20, 0);
   np_session_client_join(c2->sess);
   device_t *devs3[3] = { host, c1, c2 };
   CHECK(wait_c1_learns_c2(c1, devs3, &round, 30),
         "c1 learned of the late joiner via SYNC");
   drive_rounds(devs3, 3, &round, 3 * TEST_DELAY + 10, 0);

   np_stats_t stc;
   np_session_get_stats(c1->sess, &stc);
   np_stats_t sth;
   np_session_get_stats(host->sess, &sth);
   CHECK(np_session_state(c1->sess) == NP_STATE_RUNNING &&
         np_session_state(host->sess) == NP_STATE_RUNNING,
         "session healthy before the attacks");

   np_packet_t pkt;

   /* (a) Spoofed PAST-frame DEGRADE from a peer address into c1: without
    *     source binding this is the diverged-history DESYNC attack. */
   CHECK(np_pack_degrade(&pkt, stc.session_id, 0, stc.np_frame - 1,
                         stc.slot_generation[0]), "pack spoofed degrade (a)");
   inject_packet(c1, &LB_ADDR_C2, &pkt);

   /* (b) Spoofed PAST-frame DEGRADE from an UNREGISTERED address into the
    *     host: must be ignored (host only accepts peer notices). */
   CHECK(np_pack_degrade(&pkt, sth.session_id, 1, sth.np_frame - 1,
                         sth.slot_generation[1]), "pack spoofed degrade (b)");
   inject_packet(host, &LB_ADDR_C3, &pkt);

   /* (e) Malformed packet: valid DEGRADE with a corrupted payload_len field
    *     must die in decode (length validation), never crash or desync. */
   {
      uint8_t raw[NP_MAX_PACKET];
      size_t rawlen = 0;
      np_packet_t pmal;
      CHECK(np_pack_degrade(&pmal, stc.session_id, 0, stc.np_frame + 5,
                            stc.slot_generation[0]), "pack malformed (e)");
      CHECK(np_packet_encode(&pmal, raw, sizeof(raw), &rawlen),
            "encode malformed (e)");
      raw[12] ^= 0xFF;
      raw[13] ^= 0xFF; /* corrupt the big-endian payload_len */
      lb_bus_inject(g_bus, &LB_ADDR_HOST, &c1->addr, raw, rawlen);
   }

   drive_rounds(devs3, 3, &round, 2, 0); /* let everyone poll the injections */

   np_stats_t stA;
   np_session_get_stats(c1->sess, &stA);
   np_stats_t stH;
   np_session_get_stats(host->sess, &stH);
   CHECK(np_session_state(c1->sess) == NP_STATE_RUNNING && !stA.desynced,
         "c1 ignores DEGRADE from non-host sources");
   CHECK(np_session_state(host->sess) == NP_STATE_RUNNING && !stH.desynced,
         "host ignores DEGRADE from unregistered sources");
   CHECK(stH.neutral_frames == sth.neutral_frames,
         "spoofed DEGRADE neutralized nothing on the host");
   CHECK(stA.late_degrade_events == stc.late_degrade_events,
         "spoofed DEGRADE recorded no late events on c1");

   /* (c)+(d) From the HOST address (correct source): a wrong-generation
    *     directive for slot 2 must be REJECTED by the generation check,
    *     while the correct-generation directive for slot 0 must APPLY.
    *     Both target frame N+1; one manual frame proves both outcomes. */
   np_stats_t stB;
   np_session_get_stats(c1->sess, &stB);
   const uint32_t N = stB.np_frame;

   np_packet_t pwrong;
   CHECK(np_pack_degrade(&pwrong, stB.session_id, 2, N + 1,
                         (uint8_t)(stB.slot_generation[2] + 99)),
         "pack wrong-gen degrade (c)");
   inject_packet(c1, &LB_ADDR_HOST, &pwrong);

   np_packet_t pok;
   CHECK(np_pack_degrade(&pok, stB.session_id, 0, N + 1,
                         stB.slot_generation[0]), "pack legit degrade (d)");
   inject_packet(c1, &LB_ADDR_HOST, &pok);

   drive_round(devs3, 3, round++, 0); /* executes frame N; polls injections */

   np_session_begin_frame(c1->sess, np_monotonic_us()); /* T = N+1 */
   np_session_submit_local_input(c1->sess, device_input(c1, N + 1));
   uint32_t v0 = 0xDEADBEEFu, v2 = 0xDEADBEEFu;
   np_session_serve_input(c1->sess, 0, &v0);
   np_session_serve_input(c1->sess, 2, &v2);
   np_session_end_frame(c1->sess, np_monotonic_us());

   CHECK(v0 == 0,
         "legit host DEGRADE directive neutralizes slot 0 at the target frame");
   CHECK(v2 == (c2->base | ((N + 1 - TEST_DELAY) & 0x0FFFFFFFu)),
         "wrong-generation directive rejected: slot 2 keeps real input");
   np_stats_t stC;
   np_session_get_stats(c1->sess, &stC);
   CHECK(stC.degraded_frames == stB.degraded_frames,
         "no degraded frames around the legit directive");
   CHECK(np_session_state(c1->sess) == NP_STATE_RUNNING && !stC.desynced,
         "c1 healthy after legit DEGRADE flow");

   devices_reset();
}

/* --- transport error escalation (audit F7) -------------------------------- */

typedef struct {
   int mode; /* 1 = every recv fails; 2 = first k recvs fail, then empty */
   int k;
   int calls;
} err_ctx_t;

static int err_send(np_transport_t *t, const uint8_t *data, size_t len,
                    const np_addr_t *dst)
{
   (void)t; (void)data; (void)dst;
   return (int)len; /* pretend the send succeeded */
}

static int err_recv(np_transport_t *t, uint8_t *buf, size_t bufcap,
                    np_addr_t *src, int64_t *out_recv_us)
{
   err_ctx_t *c = (err_ctx_t *)t->ctx;
   (void)buf; (void)bufcap; (void)src; (void)out_recv_us;
   c->calls++;
   if (c->mode == 2 && c->calls > c->k)
      return 0; /* transient: healthy empty queue afterwards */
   return -1;   /* persistent receive error */
}

static int err_mcast_join(np_transport_t *t, const char *group, uint16_t port)
{
   (void)t; (void)group; (void)port;
   return 0;
}

static int err_mcast_send(np_transport_t *t, const uint8_t *data, size_t len,
                          uint16_t port)
{
   (void)t; (void)data; (void)port;
   return (int)len;
}

static void err_destroy(np_transport_t *t)
{
   if (!t) return;
   free(t->ctx);
   free(t);
}

static const np_transport_ops_t err_ops = {
   err_send, err_recv, err_mcast_join, err_mcast_send, err_destroy, NULL
};

static np_session_t *err_host_create(int mode, int k)
{
   np_compat_t compat = make_compat(0xAA, TEST_BUILD);
   err_ctx_t *c = (err_ctx_t *)calloc(1, sizeof(*c));
   if (!c) return NULL;
   c->mode = mode;
   c->k = k;
   np_transport_t *t = (np_transport_t *)calloc(1, sizeof(*t));
   if (!t) { free(c); return NULL; }
   t->ops = &err_ops;
   t->ctx = c;

   np_session_config_t cfg;
   memset(&cfg, 0, sizeof(cfg));
   cfg.role = NP_ROLE_HOST;
   cfg.port = NP_DEFAULT_PORT;
   cfg.delay_frames = TEST_DELAY;
   cfg.max_stall_us = 2000;
   cfg.grace_us = 1;
   cfg.compat = compat;
   snprintf(cfg.player_name, sizeof(cfg.player_name), "errhost");
   cfg.transport = t;
   cfg.log = NULL;
   cfg.log_ctx = NULL;
   return np_session_create(&cfg);
}

static void test_transport_error_escalation(void)
{
   /* Persistent errors: must escalate to an explicit DESYNCED, not linger
    * looking healthy while receiving nothing. */
   np_session_t *s = err_host_create(1, 0);
   CHECK(s != NULL, "error-transport session created");
   if (s)
   {
      np_session_host_start(s);
      /* Drive until the escalation fires (the host starts in HOSTING and
       * transitions inside end_frame, so gate on DESYNCED, not RUNNING). */
      for (int i = 0; i < 200 && np_session_state(s) != NP_STATE_DESYNCED; ++i)
      {
         np_session_begin_frame(s, np_monotonic_us());
         np_session_end_frame(s, np_monotonic_us());
      }
      np_stats_t st;
      np_session_get_stats(s, &st);
      CHECK(st.desynced, "persistent receive errors escalate to DESYNCED");
      CHECK(np_session_state(s) == NP_STATE_DESYNCED,
            "state is DESYNCED after persistent receive errors");
      np_session_destroy(s);
   }

   /* Transient errors (5 consecutive failures, then a healthy empty queue):
    * the streak resets, so this must NOT escalate. */
   s = err_host_create(2, 5);
   CHECK(s != NULL, "transient-error session created");
   if (s)
   {
      np_session_host_start(s);
      for (int i = 0; i < 300; ++i)
      {
         np_session_begin_frame(s, np_monotonic_us());
         np_session_end_frame(s, np_monotonic_us());
      }
      np_stats_t st;
      np_session_get_stats(s, &st);
      CHECK(!st.desynced, "transient receive errors do not desync");
      CHECK(np_session_state(s) == NP_STATE_RUNNING,
            "session still RUNNING after transient receive errors");
      np_session_destroy(s);
   }
}

static void test_disconnect_handling(void)
{
   devices_reset();
   np_compat_t compat = make_compat(0xAA, TEST_BUILD);

   device_t *host = device_create(0, NP_ROLE_HOST, LB_ADDR_HOST, compat, 0, 0,
                                  LB_ADDR_HOST, 0);
   device_t *c1 = device_create(1, NP_ROLE_CLIENT, LB_ADDR_C1, compat, 0, 0,
                                LB_ADDR_HOST, 1);

   uint32_t round = 0;
   CHECK(handshake(host, c1, 20, &round), "handshake");
   device_t *devs[2] = { host, c1 };
   drive_rounds(devs, 2, &round, 10, 0);

   /* Client leaves gracefully. */
   np_session_close(c1->sess, NP_DISC_USER);
   CHECK(np_session_state(c1->sess) == NP_STATE_CLOSED, "client CLOSED");

   /* Host processes the DISCONNECT, then runs past the buffered-input
    * window: after that the disconnected slot must be neutral instantly. */
   uint32_t buttons = 0;
   for (int i = 0; i < TEST_DELAY + 4; ++i)
   {
      np_session_begin_frame(host->sess, np_monotonic_us());
      np_session_submit_local_input(host->sess, device_input(host, round));
      np_session_serve_input(host->sess, 1, &buttons);
      np_session_end_frame(host->sess, np_monotonic_us());
      round++;
   }

   np_stats_t st;
   np_session_get_stats(host->sess, &st);
   CHECK(np_session_state(host->sess) == NP_STATE_RUNNING, "host keeps running");
   CHECK((st.players_connected & (1u << 1)) == 0, "host marks client disconnected");
   CHECK(buttons == 0, "disconnected slot served NEUTRAL without stalling");

   devices_reset();
}

static void test_discovery_auto_join(void)
{
   devices_reset();
   np_compat_t compat = make_compat(0xAA, TEST_BUILD);

   /* The host must remain HOSTING long enough to multicast ANNOUNCE
    * packets, so use a realistic grace period and pace the rounds. */
   g_grace_override_us = 40000; /* 40 ms */
   device_t *host = device_create(0, NP_ROLE_HOST, LB_ADDR_HOST, compat, 1, 0,
                                  LB_ADDR_HOST, 0);
   /* discovery client: no manual address, multicast-joined transport */
   device_t *client = device_create(1, NP_ROLE_CLIENT, LB_ADDR_C1, compat, 1, 1,
                                    LB_ADDR_HOST, 0);

   np_session_host_start(host->sess);
   np_session_client_join(client->sess);

   device_t *devs[2] = { host, client };
   uint32_t round = 0;
   int ok = 0;
   for (int i = 0; i < 60; ++i)
   {
      drive_round(devs, 2, round++, 2000); /* 2 ms per round */
      if (np_session_state(client->sess) == NP_STATE_RUNNING)
      {
         ok = 1;
         break;
      }
   }
   CHECK(ok, "discovery client auto-joined and reached RUNNING");
   CHECK(np_session_local_slot(client->sess) == 1, "discovery client got slot 1");

   devices_reset();
}

static void test_rtt_measurement(void)
{
   devices_reset();
   np_compat_t compat = make_compat(0xAA, TEST_BUILD);

   device_t *host = device_create(0, NP_ROLE_HOST, LB_ADDR_HOST, compat, 0, 0,
                                  LB_ADDR_HOST, 0);
   device_t *client = device_create(1, NP_ROLE_CLIENT, LB_ADDR_C1, compat, 0, 0,
                                    LB_ADDR_HOST, 1);

   uint32_t round = 0;
   CHECK(handshake(host, client, 20, &round), "handshake");
   device_t *devs[2] = { host, client };
   /* Keepalive interval is compile-time shortened for tests; pace rounds so
    * a few PING/PONG exchanges happen. */
   drive_rounds(devs, 2, &round, 25, 3000);

   np_stats_t st;
   np_session_get_stats(client->sess, &st);
   CHECK(st.rtt_us > 0, "RTT measured via PING/PONG");

   devices_reset();
}

static void test_peer_timeout(void)
{
   devices_reset();
   np_compat_t compat = make_compat(0xAA, TEST_BUILD);

   device_t *host = device_create(0, NP_ROLE_HOST, LB_ADDR_HOST, compat, 0, 0,
                                  LB_ADDR_HOST, 0);
   device_t *c1 = device_create(1, NP_ROLE_CLIENT, LB_ADDR_C1, compat, 0, 0,
                                LB_ADDR_HOST, 1);

   uint32_t round = 0;
   CHECK(handshake(host, c1, 20, &round), "handshake");
   device_t *devs[2] = { host, c1 };
   drive_rounds(devs, 2, &round, 5, 0);

   /* Client goes silent; host keeps running past the (test-shortened)
    * peer timeout. */
   for (int i = 0; i < 6; ++i)
   {
      np_session_begin_frame(host->sess, np_monotonic_us());
      np_session_submit_local_input(host->sess, device_input(host, round));
      np_session_end_frame(host->sess, np_monotonic_us());
      round++;
      np_sleep_us(120000); /* 120ms x 6 > 500ms test timeout */
   }

   np_stats_t st;
   np_session_get_stats(host->sess, &st);
   CHECK(np_session_state(host->sess) == NP_STATE_RUNNING, "host still running");
   CHECK((st.players_connected & (1u << 1)) == 0, "silent peer timed out");

   devices_reset();
}

static void test_join_timeout(void)
{
   devices_reset();
   np_compat_t compat = make_compat(0xAA, TEST_BUILD);

   np_addr_t nowhere = { 0x0A000063u, 29999 }; /* no endpoint listens here */
   device_t *client = device_create(1, NP_ROLE_CLIENT, LB_ADDR_C1, compat, 0, 0,
                                    nowhere, 1);

   np_session_client_join(client->sess);
   CHECK(np_session_state(client->sess) == NP_STATE_JOINING, "JOINING state");

   device_t *devs[1] = { client };
   uint32_t round = 0;
   /* join timeout is compile-time shortened (300ms in the test build) */
   for (int i = 0; i < 5 && np_session_state(client->sess) == NP_STATE_JOINING; ++i)
   {
      drive_round(devs, 1, round++, 80000); /* 80ms x 5 > 300ms */
   }
   CHECK(np_session_state(client->sess) == NP_STATE_FAILED, "join timed out -> FAILED");

   devices_reset();
}

static void test_status_string(void)
{
   devices_reset();
   np_compat_t compat = make_compat(0xAA, TEST_BUILD);

   device_t *host = device_create(0, NP_ROLE_HOST, LB_ADDR_HOST, compat, 0, 0,
                                  LB_ADDR_HOST, 0);
   device_t *client = device_create(1, NP_ROLE_CLIENT, LB_ADDR_C1, compat, 0, 0,
                                    LB_ADDR_HOST, 1);

   char buf[256];
   np_session_status_string(host->sess, buf, sizeof(buf));
   CHECK(strstr(buf, "state=IDLE") != NULL, "idle status string");

   uint32_t round = 0;
   handshake(host, client, 20, &round);
   np_session_status_string(host->sess, buf, sizeof(buf));
   CHECK(strstr(buf, "state=RUNNING") != NULL, "running status string");
   CHECK(strstr(buf, "frame=") != NULL, "status includes frame");
   CHECK(strstr(buf, "slot=0") != NULL, "status includes host slot");

   devices_reset();
}

int main(void)
{
   printf("=== netplay session unit tests ===\n");
   RUN(test_handshake_and_slots);
   RUN(test_reject_rom_mismatch);
   RUN(test_reject_core_mismatch);
   RUN(test_reject_session_full);
   RUN(test_serve_input_inactive_before_running);
   RUN(test_input_sync_delayed_serving);
   RUN(test_packet_loss_neutral_fallback);
   RUN(test_reorder_buffering);
   RUN(test_late_join_symmetry);
   RUN(test_late_join_client_window);
   RUN(test_sync_source_binding);
   RUN(test_degrade_source_binding);
   RUN(test_transport_error_escalation);
   RUN(test_disconnect_handling);
   RUN(test_discovery_auto_join);
   RUN(test_rtt_measurement);
   RUN(test_peer_timeout);
   RUN(test_join_timeout);
   RUN(test_status_string);
   printf("\n=== %d checks, %d failed ===\n", g_run, g_failed);
   printf(g_failed ? "TESTS FAILED\n" : "ALL TESTS PASSED\n");
   return g_failed ? 1 : 0;
}
