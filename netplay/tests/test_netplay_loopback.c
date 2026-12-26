/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64Plus-Next - tests/test_netplay_loopback.c                      *
 *   Integration tests: multi-device netplay over the loopback bus with     *
 *   generated controller input sequences and simulated packet loss.        *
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

#define D 3   /* delay frames */

typedef struct {
   np_session_t   *sess;
   np_addr_t       addr;
   uint32_t        base;
   int             is_host;
} device_t;

static lb_bus_t *g_bus;
static int64_t g_grace_override_us = 0;

static np_compat_t make_compat(uint8_t seed, uint32_t build)
{
   np_compat_t c;
   memset(&c, 0, sizeof(c));
   memset(c.md5, seed, 16);
   c.core_build_hash = build;
   c.proto_version = NP_PROTOCOL_VERSION;
   return c;
}

static device_t *device_create(lb_bus_t *bus, int idx, np_role_t role,
                               np_addr_t addr, np_compat_t compat,
                               int multicast, int use_discovery,
                               np_addr_t host_addr, int have_host_addr)
{
   device_t *d = (device_t *)calloc(1, sizeof(device_t));
   np_transport_t *t = lb_endpoint_create(bus, addr, multicast);
   if (!t) { free(d); return NULL; }

   np_session_config_t cfg;
   memset(&cfg, 0, sizeof(cfg));
   cfg.role = role;
   cfg.port = NP_DEFAULT_PORT;
   cfg.host_addr = host_addr;
   cfg.have_host_addr = have_host_addr;
   cfg.use_discovery = use_discovery;
   cfg.delay_frames = D;
   cfg.wait_budget_us = 1500;
   cfg.grace_us = g_grace_override_us > 0 ? g_grace_override_us : 1;
   cfg.compat = compat;
   snprintf(cfg.player_name, sizeof(cfg.player_name), "phone%d", idx);
   cfg.transport = t;
   cfg.log = NULL;

   d->sess = np_session_create(&cfg);
   d->addr = addr;
   d->is_host = (role == NP_ROLE_HOST);
   d->base = role == NP_ROLE_HOST ? 0x10000000u
                                  : 0x20000000u + (uint32_t)idx * 0x01000000u;
   if (!d->sess) { free(d); return NULL; }
   return d;
}

static void device_destroy(device_t *d)
{
   if (d) { np_session_destroy(d->sess); free(d); }
}

static uint32_t input_value(const device_t *d, uint32_t frame)
{
   /* Generated controller sequence: distinctive per (device, frame). */
   return d->base | (frame & 0x0FFFFFFFu);
}

/* One synchronized round across all devices. */
static void drive_round(device_t **devs, int n, uint32_t frame,
                        int sleep_us)
{
   for (int i = 0; i < n; ++i)
   {
      np_session_begin_frame(devs[i]->sess, np_monotonic_us());
      np_session_submit_local_input(devs[i]->sess, input_value(devs[i], frame));
      np_session_end_frame(devs[i]->sess, np_monotonic_us());
      if (sleep_us > 0)
         np_sleep_us(sleep_us);
   }
}

/* --- integration test 1: three devices, clean network --------------------- */

static void test_three_device_lockstep(void)
{
   g_grace_override_us = 0;
   g_bus = lb_bus_create();
   np_compat_t compat = make_compat(0x5A, 0x1234u);

   device_t *host = device_create(g_bus, 0, NP_ROLE_HOST, LB_ADDR_HOST, compat, 1, 0, LB_ADDR_HOST, 0);
   device_t *c1 = device_create(g_bus, 1, NP_ROLE_CLIENT, LB_ADDR_C1, compat, 0, 0, LB_ADDR_HOST, 1);
   device_t *c2 = device_create(g_bus, 2, NP_ROLE_CLIENT, LB_ADDR_C2, compat, 0, 0, LB_ADDR_HOST, 1);
   CHECK(host && c1 && c2, "devices created");

   np_session_host_start(host->sess);
   np_session_client_join(c1->sess);
   np_session_client_join(c2->sess);

   device_t *devs[3] = { host, c1, c2 };
   uint32_t frame = 0;

   /* handshake + warmup */
   int ok = 0;
   for (int i = 0; i < 30; ++i)
   {
      drive_round(devs, 3, frame++, 0);
      if (np_session_state(c1->sess) == NP_STATE_RUNNING &&
          np_session_state(c2->sess) == NP_STATE_RUNNING)
      { ok = 1; break; }
   }
   CHECK(ok, "all devices reached RUNNING");

   /* run 200 rounds */
   for (int i = 0; i < 200; ++i)
      drive_round(devs, 3, frame++, 0);

   np_stats_t sh, s1, s2;
   np_session_get_stats(host->sess, &sh);
   np_session_get_stats(c1->sess, &s1);
   np_session_get_stats(c2->sess, &s2);

   CHECK(sh.np_frame == s1.np_frame && s1.np_frame == s2.np_frame,
         "frame numbers stay locked across 3 devices");
   CHECK(sh.degraded_frames == 0 && s1.degraded_frames == 0 && s2.degraded_frames == 0,
         "no degraded frames on a clean network");

   /* Verify relayed inputs at the final frame: c2 must serve host's and
    * c1's inputs captured D frames earlier. */
   uint32_t F = sh.np_frame;
   np_session_begin_frame(c2->sess, np_monotonic_us());
   np_session_submit_local_input(c2->sess, input_value(c2, F));
   uint32_t v0 = 0, v1 = 0, own = 0;
   np_session_serve_input(c2->sess, 0, &v0);
   np_session_serve_input(c2->sess, 1, &v1);
   np_session_serve_input(c2->sess, 2, &own);
   np_session_end_frame(c2->sess, np_monotonic_us());

   CHECK(v0 == input_value(host, F - D), "c2 serves host input (D-delayed)");
   CHECK(v1 == input_value(c1, F - D), "c2 serves relayed c1 input (D-delayed)");
   CHECK(own == input_value(c2, F - D), "c2 serves its own delayed input");

   device_destroy(host); device_destroy(c1); device_destroy(c2);
   lb_bus_destroy(g_bus);
   g_bus = NULL;
}

/* --- integration test 2: lossy network ------------------------------------ */

/* Deterministic pseudo-random loss: drop 1 of every 8 packets sent by the
 * two clients (cycling), while host packets always arrive. */
static void apply_lossy_pattern(lb_bus_t *bus, unsigned round)
{
   if ((round % 8u) == 3u) lb_bus_drop_next(bus, (1u << 1) | (1u << 2), 1);
   if ((round % 8u) == 5u) lb_bus_drop_next(bus, (1u << 1) | (1u << 2), 1);
}

static void test_lossy_network_resilience(void)
{
   g_grace_override_us = 0;
   g_bus = lb_bus_create();
   np_compat_t compat = make_compat(0x5A, 0x1234u);

   device_t *host = device_create(g_bus, 0, NP_ROLE_HOST, LB_ADDR_HOST, compat, 0, 0, LB_ADDR_HOST, 0);
   device_t *c1 = device_create(g_bus, 1, NP_ROLE_CLIENT, LB_ADDR_C1, compat, 0, 0, LB_ADDR_HOST, 1);
   device_t *c2 = device_create(g_bus, 2, NP_ROLE_CLIENT, LB_ADDR_C2, compat, 0, 0, LB_ADDR_HOST, 1);
   CHECK(host && c1 && c2, "devices created");

   np_session_host_start(host->sess);
   np_session_client_join(c1->sess);
   np_session_client_join(c2->sess);

   device_t *devs[3] = { host, c1, c2 };
   uint32_t frame = 0;

   int ok = 0;
   for (int i = 0; i < 30 && !ok; ++i)
   {
      apply_lossy_pattern(g_bus, frame);
      drive_round(devs, 3, frame++, 0);
      if (np_session_state(c1->sess) == NP_STATE_RUNNING &&
          np_session_state(c2->sess) == NP_STATE_RUNNING)
         ok = 1;
   }
   CHECK(ok, "handshake survives lossy pattern");

   /* 300 rounds under deterministic loss. */
   for (int i = 0; i < 300; ++i)
   {
      apply_lossy_pattern(g_bus, frame);
      drive_round(devs, 3, frame++, 0);
   }

   np_stats_t sh, s1, s2;
   np_session_get_stats(host->sess, &sh);
   np_session_get_stats(c1->sess, &s1);
   np_session_get_stats(c2->sess, &s2);

   /* 1) Frame lockstep is preserved regardless of loss (bounded-delay
    *    model: missing input degrades to neutral, never skips frames). */
   CHECK(sh.np_frame == s1.np_frame && s1.np_frame == s2.np_frame,
         "lossy: frame numbers stay locked");

   /* 2) All sessions remain RUNNING (no spurious failures/timeouts). */
   CHECK(np_session_state(host->sess) == NP_STATE_RUNNING, "host RUNNING");
   CHECK(np_session_state(c1->sess) == NP_STATE_RUNNING, "c1 RUNNING");
   CHECK(np_session_state(c2->sess) == NP_STATE_RUNNING, "c2 RUNNING");

   /* 3) Loss produced bounded, counted degradation - and recovery. */
   CHECK(sh.degraded_frames > 0, "host observed degraded frames from loss");
   CHECK(sh.degraded_frames < 300, "degradation bounded (well under frame count)");

   /* 4) After a clean stretch, correct inputs are served again. */
   for (int i = 0; i < 20; ++i)   /* no loss injection here */
      drive_round(devs, 3, frame++, 0);

   uint32_t F = sh.np_frame;
   np_stats_t sh2;
   np_session_get_stats(host->sess, &sh2);
   F = sh2.np_frame;
   np_session_begin_frame(host->sess, np_monotonic_us());
   np_session_submit_local_input(host->sess, input_value(host, F));
   uint32_t v1 = 0, v2 = 0;
   np_session_serve_input(host->sess, 1, &v1);
   np_session_serve_input(host->sess, 2, &v2);
   np_session_end_frame(host->sess, np_monotonic_us());
   CHECK(v1 == input_value(c1, F - D), "post-loss recovery: c1 input correct");
   CHECK(v2 == input_value(c2, F - D), "post-loss recovery: c2 input correct");

   device_destroy(host); device_destroy(c1); device_destroy(c2);
   lb_bus_destroy(g_bus);
   g_bus = NULL;
}

/* --- integration test 3: discovery + manual join mix ----------------------- */

static void test_mixed_discovery_and_manual(void)
{
   g_bus = lb_bus_create();
   g_grace_override_us = 40000; /* host must stay HOSTING to announce */
   np_compat_t compat = make_compat(0x77, 0x9999u);

   device_t *host = device_create(g_bus, 0, NP_ROLE_HOST, LB_ADDR_HOST, compat, 1, 0, LB_ADDR_HOST, 0);
   device_t *manual = device_create(g_bus, 1, NP_ROLE_CLIENT, LB_ADDR_C1, compat, 0, 0, LB_ADDR_HOST, 1);
   np_addr_t disc_addr = { 0x0A000005u, 29880 };
   device_t *disc = device_create(g_bus, 2, NP_ROLE_CLIENT, disc_addr, compat, 1, 1,
                                  LB_ADDR_HOST, 0);
   CHECK(host && manual && disc, "devices created");

   np_session_host_start(host->sess);
   np_session_client_join(manual->sess);
   np_session_client_join(disc->sess);

   device_t *devs[3] = { host, manual, disc };
   uint32_t frame = 0;
   int ok = 0;
   for (int i = 0; i < 60; ++i)
   {
      drive_round(devs, 3, frame++, 2000); /* 2 ms per round */
      if (np_session_state(manual->sess) == NP_STATE_RUNNING &&
          np_session_state(disc->sess) == NP_STATE_RUNNING)
      { ok = 1; break; }
   }
   CHECK(ok, "manual + discovery clients both reach RUNNING");
   CHECK(np_session_local_slot(manual->sess) != np_session_local_slot(disc->sess),
         "distinct slots assigned");

   device_destroy(host); device_destroy(manual); device_destroy(disc);
   lb_bus_destroy(g_bus);
   g_bus = NULL;
}

/* --- integration test 4: host departure ------------------------------------ */

static void test_host_departure(void)
{
   g_grace_override_us = 0;
   g_bus = lb_bus_create();
   np_compat_t compat = make_compat(0x5A, 0x1234u);

   device_t *host = device_create(g_bus, 0, NP_ROLE_HOST, LB_ADDR_HOST, compat, 0, 0, LB_ADDR_HOST, 0);
   device_t *c1 = device_create(g_bus, 1, NP_ROLE_CLIENT, LB_ADDR_C1, compat, 0, 0, LB_ADDR_HOST, 1);
   CHECK(host && c1, "devices created");

   np_session_host_start(host->sess);
   np_session_client_join(c1->sess);

   device_t *devs[2] = { host, c1 };
   uint32_t frame = 0;
   for (int i = 0; i < 20; ++i)
      drive_round(devs, 2, frame++, 0);
   CHECK(np_session_state(c1->sess) == NP_STATE_RUNNING, "client running");

   /* Host leaves. */
   np_session_close(host->sess, NP_DISC_USER);

   /* Client keeps running but must observe host loss and stay safe. */
   for (int i = 0; i < 5; ++i)
   {
      np_session_begin_frame(c1->sess, np_monotonic_us());
      np_session_submit_local_input(c1->sess, input_value(c1, frame));
      np_session_end_frame(c1->sess, np_monotonic_us());
      frame++;
   }

   np_stats_t st;
   np_session_get_stats(c1->sess, &st);
   CHECK(np_session_state(c1->sess) == NP_STATE_RUNNING,
         "client stays RUNNING (neutral fallback, no crash)");
   CHECK(!st.host_reachable, "client marks host unreachable");

   /* Client's own port keeps serving its own delayed input. */
   uint32_t own = 0;
   np_session_begin_frame(c1->sess, np_monotonic_us());
   np_session_submit_local_input(c1->sess, input_value(c1, frame));
   bool served = np_session_serve_input(c1->sess, 1, &own);
   np_session_end_frame(c1->sess, np_monotonic_us());
   CHECK(served && own == input_value(c1, frame - D),
         "client serves its own input after host departure");

   device_destroy(host); device_destroy(c1);
   lb_bus_destroy(g_bus);
   g_bus = NULL;
}

int main(void)
{
   printf("=== netplay loopback integration tests ===\n");
   RUN(test_three_device_lockstep);
   RUN(test_lossy_network_resilience);
   RUN(test_mixed_discovery_and_manual);
   RUN(test_host_departure);
   printf("\n=== %d checks, %d failed ===\n", g_run, g_failed);
   printf(g_failed ? "TESTS FAILED\n" : "ALL TESTS PASSED\n");
   return g_failed ? 1 : 0;
}