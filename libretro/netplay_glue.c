/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64Plus-Next - netplay_glue.c                                      *
 *   Glue between the libretro core and the local netplay subsystem.         *
 *                                                                         *
 *   Copyright (C) 2026 Mupen64Plus-Next contributors                      *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

/*
 * Responsibilities:
 *  - Read the optional <system>/Mupen64plus/netplay.conf manual settings
 *    (libretro core options cannot carry free-text IPs in v1).
 *  - Build the compatibility identity from ROM_SETTINGS.MD5 + core build.
 *  - Create/start the np_session_t (host or client) on ROM load.
 *  - Drive per-frame stepping around the emulation step in retro_run.
 *  - Serve remote/neutral controller states into the real N64 controller
 *    input path via mupen_netplay_serve_input().
 *
 * Threading: everything here runs on the frontend/emulation thread. With the
 * threaded renderer enabled, netplay refuses to start (v1 limitation) so no
 * cross-thread state exists.
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdarg.h>

#include <libretro.h>
#include "mupen64plus-next_common.h"
#include "netplay_glue.h"
#include "netplay_session.h"
#include "netplay_transport.h"
#include "viewport.h"
#include "netplay_viewport.h"
#include "viewport_isolation.h"
#include "viewport_identity.h"
#include "api/m64p_types.h"
#include "api/m64p_plugin.h"
#include "main/rom.h"

#ifndef GIT_VERSION
#define GIT_VERSION "unknown"
#endif
#ifndef CORE_NAME
#define CORE_NAME "mupen64plus"
#endif

/* Fallback path buffer size (PATH_MAX may be unavailable on some platforms). */
#ifndef PATH_MAX_FALLBACK
#define PATH_MAX_FALLBACK 512
#endif

/* From the libretro controller input plugin (emulate_game_controller_via_libretro.c):
 * reads the LOCAL frontend state for a port, bypassing netplay serving. */
extern void mupen_input_capture_raw(int Control, BUTTONS *Keys);

/* Frontend logging callback (defined in libretro.c). */
extern retro_log_printf_t log_cb;

#define NPGL_CONF_DIR  "Mupen64plus"
#define NPGL_CONF_FILE "netplay.conf"

typedef struct {
   char     join_ip[64];
   uint16_t join_port;
   uint16_t host_port;
   char     player_name[NP_NAME_SIZE + 1];
   int      discovery;      /* client: auto-discover when join_ip empty */
   int      delay_frames;   /* 0 = session default */
   int      grace_ms;       /* host: join grace period */
   int      local_port;     /* frontend controller port captured for OUR input
                             * (separate from the netplay slot); default 0 */
   int      max_stall_ms;   /* bounded productive wait for slow peers; 0 = default */
   int      viewport_render;/* experimental per-player viewport presentation */
} npgl_conf_t;

/* Single-instance context (P2 boundary formalization): ALL glue state lives
 * in one context struct. One core instance == one netplay session; the
 * static instance preserves the exact previous semantics (every old
 * initializer was zero-equivalent: NULL / NPGL_MODE_DISABLED==0 / "" / 0)
 * while making ownership explicit and letting a future multi-session
 * adapter instantiate per-context without restructuring call sites. */
typedef struct {
   np_session_t   *session;           /* owned; NULL when no session */
   int             mode;              /* requested mode (core option) */
   char            last_status[160];  /* previous status string (log-once) */
   int             threaded_warned;   /* one-time Threaded-Renderer warning */

   /* Per-device viewport targeting decision (netplay_viewport layer),
    * updated every frame. Consumed by the decision/publish bridge below;
    * the renderer queries the PUBLISHED state via vpi_get_target() - the
    * default rendering path is never altered by this glue. */
   npv_target_t    npv_target;
   const char     *npv_last_reason;
   int             npv_optin;

   /* Publisher-monotonic generation for renderer isolation targets: bumped
    * on every publish so vpi_publish() can reject stale/duplicate targets. */
   uint32_t        npv_publish_gen;

   /* Last-seen input hash per frontend/netplay port (0-3), for the identity
    * correlator's input side. Reset on session teardown (fresh per session). */
   uint32_t        npv_input_hash[4];
   int             npv_input_hash_valid[4];
} npgl_ctx_t;

static npgl_ctx_t g_np; /* zero-init == the previous static initializers */

/* --- logging ------------------------------------------------------------- */

static void npgl_log(enum retro_log_level level, const char *fmt, ...)
{
   char buf[512];
   va_list ap;
   if (!log_cb)
      return;
   va_start(ap, fmt);
   vsnprintf(buf, sizeof(buf), fmt, ap);
   va_end(ap);
   log_cb(level, CORE_NAME ": [netplay] %s\n", buf);
}

/* Forward declarations (defined below). */
static void npgl_capture_local_input(void *ctx, int port, uint32_t *buttons);

/* Session-internal log sink: forward netplay session diagnostics to the
 * frontend log (tagged [netplay]). */
static void npgl_session_log(void *ctx, const char *fmt, ...)
{
   char buf[512];
   va_list ap;
   (void)ctx;
   va_start(ap, fmt);
   vsnprintf(buf, sizeof(buf), fmt, ap);
   va_end(ap);
   npgl_log(RETRO_LOG_INFO, "%s", buf);
}

/* --- configuration file ---------------------------------------------------- */

static void npgl_conf_defaults(npgl_conf_t *c)
{
   memset(c, 0, sizeof(*c));
   c->join_port   = NP_DEFAULT_PORT;
   c->host_port   = NP_DEFAULT_PORT;
   c->discovery   = 1;
   c->grace_ms    = 3000;
   c->local_port  = 0;      /* touchscreen / frontend port 0 by default */
   c->max_stall_ms = 100;   /* matches the session default productive wait */
   snprintf(c->player_name, sizeof(c->player_name), "player");
}

static void npgl_conf_apply(npgl_conf_t *c, const char *key, const char *val)
{
   if (!key || !val || !*val)
      return;
   if (!strcmp(key, "join_ip"))
      snprintf(c->join_ip, sizeof(c->join_ip), "%s", val);
   else if (!strcmp(key, "join_port"))
      c->join_port = (uint16_t)atoi(val);
   else if (!strcmp(key, "host_port"))
      c->host_port = (uint16_t)atoi(val);
   else if (!strcmp(key, "player_name"))
      snprintf(c->player_name, sizeof(c->player_name), "%s", val);
   else if (!strcmp(key, "discovery"))
      c->discovery = (!strcmp(val, "off") || !strcmp(val, "0") ||
                      !strcmp(val, "false")) ? 0 : 1;
   else if (!strcmp(key, "delay_frames"))
      c->delay_frames = atoi(val);
   else if (!strcmp(key, "grace_ms"))
      c->grace_ms = atoi(val);
   else if (!strcmp(key, "local_port"))
      c->local_port = atoi(val);
   else if (!strcmp(key, "max_stall_ms"))
      c->max_stall_ms = atoi(val);
   else if (!strcmp(key, "viewport_render"))
      c->viewport_render = (!strcmp(val, "on") || !strcmp(val, "1") ||
                            !strcmp(val, "true")) ? 1 : 0;
}

static void npgl_read_conf(npgl_conf_t *c)
{
   const char *sysdir = NULL;
   char path[PATH_MAX_FALLBACK];
   FILE *f;
   char line[256];

   npgl_conf_defaults(c);

   if (environ_cb && environ_cb(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &sysdir) && sysdir)
   {
      snprintf(path, sizeof(path), "%s/%s/%s", sysdir, NPGL_CONF_DIR, NPGL_CONF_FILE);
      f = fopen(path, "r");
      if (!f)
         return;
      while (fgets(line, sizeof(line), f))
      {
         char *p = line;
         char *eq, *hash, *nl;
         /* strip comments */
         hash = strchr(p, '#');
         if (hash) *hash = '\0';
         eq = strchr(p, '=');
         if (!eq)
            continue;
         *eq = '\0';
         nl = strchr(p, '\n'); if (nl) *nl = '\0';
         nl = strchr(p, '\r'); if (nl) *nl = '\0';
         /* trim trailing spaces of key, leading spaces of value */
         {
            char *e = eq - 1;
            while (e >= p && (*e == ' ' || *e == '\t')) { *e = '\0'; --e; }
         }
         {
            char *v = eq + 1;
            while (*v == ' ' || *v == '\t') ++v;
            npgl_conf_apply(c, p, v);
         }
      }
      fclose(f);
      npgl_log(RETRO_LOG_INFO, "loaded %s\n", path);
   }
}

/* --- compatibility identity -------------------------------------------------- */

static void npgl_build_compat(np_compat_t *compat)
{
   memset(compat, 0, sizeof(*compat));
   compat->proto_version = NP_PROTOCOL_VERSION;
   if (!np_md5_hex_to_raw(ROM_SETTINGS.MD5, compat->md5))
      memset(compat->md5, 0, sizeof(compat->md5)); /* unknown ROM: all-zero md5 */
   compat->core_build_hash = np_core_build_hash(GIT_VERSION, CORE_NAME);
}

/* --- session lifecycle ---------------------------------------------------------- */

static void npgl_teardown(void)
{
   if (g_np.session)
   {
      np_session_close(g_np.session, NP_DISC_USER);
      np_session_destroy(g_np.session); /* owns + destroys the transport */
      g_np.session = NULL;
   }
   g_np.last_status[0] = '\0';
   /* The session is gone: npgl_end_frame() will early-return from now on, so
    * the periodic bridge can no longer clear the renderer target. Clear it
    * HERE so a previous session's viewport selection can never leak into
    * solo play, the next session, or a reloaded ROM (§4). */
   vpi_clear();
   /* Identity evidence state is per-session: start clean. */
   memset(g_np.npv_input_hash, 0, sizeof(g_np.npv_input_hash));
   memset(g_np.npv_input_hash_valid, 0, sizeof(g_np.npv_input_hash_valid));
}

void npgl_set_mode(int mode)
{
   g_np.mode = mode;
}

int npgl_get_mode(void)
{
   return g_np.mode;
}

bool npgl_active(void)
{
   return g_np.session != NULL &&
          np_session_state(g_np.session) == NP_STATE_RUNNING;
}

void npgl_on_rom_loaded(void)
{
   npgl_conf_t conf;
   np_compat_t compat;
   np_transport_t *transport = NULL;
   np_session_config_t cfg;
   char *t_err = NULL;
   np_addr_t host_addr;
   int have_host_addr = 0;

   if (g_np.mode == NPGL_MODE_DISABLED)
      return;

   npgl_teardown(); /* idempotent: fresh session per ROM */

   if (EnableThreadedRenderer)
   {
      /* v1 limitation: the bounded-delay model steps frames from the
       * frontend thread; the threaded renderer decouples emulation from it.
       * Refuse to start instead of risking desync. */
      if (!g_np.threaded_warned)
      {
         g_np.threaded_warned = 1;
         npgl_log(RETRO_LOG_ERROR,
            "netplay requires the Threaded Renderer to be DISABLED "
            "(core option). Continuing in single-player mode.\n");
      }
      return;
   }

   npgl_read_conf(&conf);
   g_np.npv_optin = conf.viewport_render;
   npgl_build_compat(&compat);

   memset(&cfg, 0, sizeof(cfg));
   cfg.delay_frames     = conf.delay_frames;   /* 0 -> session default */
   cfg.max_stall_us     = (int64_t)conf.max_stall_ms * 1000; /* 0 -> default */
   cfg.grace_us         = (int64_t)conf.grace_ms * 1000;
   cfg.local_input_port = conf.local_port;     /* frontend port for OUR input */
   cfg.capture_fn       = npgl_capture_local_input;
   cfg.capture_ctx      = NULL;
   cfg.compat           = compat;
   cfg.port             = NP_DEFAULT_PORT;
   snprintf(cfg.player_name, sizeof(cfg.player_name), "%s", conf.player_name);
   cfg.log              = npgl_session_log;
   cfg.log_ctx          = NULL;

   if (g_np.mode == NPGL_MODE_HOST)
   {
      cfg.role = NP_ROLE_HOST;
      cfg.port = conf.host_port;
      transport = np_transport_udp_create((int)conf.host_port, 1,
                                          NP_DISCOVERY_PORT, &t_err);
      if (!transport)
      {
         npgl_log(RETRO_LOG_ERROR, "host: cannot bind UDP port %u (%s)\n",
                  (unsigned)conf.host_port, t_err ? t_err : "?");
         free(t_err);
         return;
      }
   }
   else /* CLIENT */
   {
      cfg.role = NP_ROLE_CLIENT;
      cfg.port = conf.join_port;
      if (conf.join_ip[0])
      {
         have_host_addr = np_addr_parse_v4(conf.join_ip, conf.join_port, &host_addr);
         if (!have_host_addr)
         {
            npgl_log(RETRO_LOG_ERROR, "client: invalid join_ip '%s'\n", conf.join_ip);
            return;
         }
         cfg.have_host_addr = 1;
         cfg.host_addr = host_addr;
         transport = np_transport_udp_create(0, 0, 0, &t_err);
      }
      else if (conf.discovery)
      {
         /* Auto-discovery: bind the discovery port and join the multicast
          * group; the first compatible ANNOUNCE is joined automatically. */
         cfg.use_discovery = 1;
         transport = np_transport_udp_create((int)NP_DISCOVERY_PORT, 1,
                                             NP_DISCOVERY_PORT, &t_err);
      }
      else
      {
         npgl_log(RETRO_LOG_ERROR,
            "client: no join_ip configured and discovery disabled; "
            "set join_ip in %s/%s/%s or enable discovery\n",
            "<system>", NPGL_CONF_DIR, NPGL_CONF_FILE);
         return;
      }
      if (!transport)
      {
         npgl_log(RETRO_LOG_ERROR, "client: cannot create UDP transport (%s)\n",
                  t_err ? t_err : "?");
         free(t_err);
         return;
      }
   }

   cfg.transport = transport;

   g_np.session = np_session_create(&cfg);
   if (!g_np.session)
   {
      npgl_log(RETRO_LOG_ERROR, "failed to create netplay session\n");
      np_transport_destroy(transport);
      return;
   }

   if (g_np.mode == NPGL_MODE_HOST)
   {
      if (np_session_host_start(g_np.session) != 0)
      {
         npgl_log(RETRO_LOG_ERROR, "host start failed\n");
         npgl_teardown();
         return;
      }
      npgl_log(RETRO_LOG_INFO,
               "hosting on port %u (grace %d ms, delay %d). Players: join via "
               "discovery or by setting join_ip=%s\n",
               (unsigned)conf.host_port, conf.grace_ms,
               cfg.delay_frames > 0 ? cfg.delay_frames : NP_DEFAULT_DELAY_FRAMES,
               "<this device's LAN IP>");
   }
   else
   {
      if (np_session_client_join(g_np.session) != 0)
      {
         npgl_log(RETRO_LOG_ERROR, "client join failed\n");
         npgl_teardown();
         return;
      }
   }
}

/* capture_fn for the session: reads the LOCAL frontend controller state for
 * `port` (the configured local input port, e.g. the Android touchscreen on
 * port 0) - completely independent of the netplay slot this device occupies.
 * The session tags it T+D and transmits it under our slot. */
static void npgl_capture_local_input(void *ctx, int port, uint32_t *buttons)
{
   BUTTONS keys;
   (void)ctx;
   memset(&keys, 0, sizeof(keys));
   if (port >= 0 && port < 4)
      mupen_input_capture_raw(port, &keys);
   if (buttons)
      *buttons = keys.Value;
}

/* Feed per-port input hashes to the identity correlator (input side of the
 * player<->view evidence). Uses the SERVED state - exactly what the game
 * consumes this frame (local port: own captured input; remote ports:
 * relayed inputs), which is deterministic across devices. Only runs while a
 * session is RUNNING: 4 tiny FNV-1a hashes + compares per frame (§12). */
static void npgl_feed_identity_inputs(void)
{
   if (!g_np.session ||
       np_session_state(g_np.session) != NP_STATE_RUNNING)
      return;
   for (int port = 0; port < 4; ++port)
   {
      uint32_t v = 0;
      (void)np_session_serve_input(g_np.session, port, &v);
      uint32_t h = 2166136261u;
      for (int b = 0; b < 4; ++b)
      {
         h ^= (v >> (8 * b)) & 0xFFu;
         h *= 16777619u;
      }
      if (h == 0u)
         h = 1u;
      if (!g_np.npv_input_hash_valid[port] || h != g_np.npv_input_hash[port])
      {
         g_np.npv_input_hash[port] = h;
         g_np.npv_input_hash_valid[port] = 1;
         vp_identity_input_changed(port, h);
      }
   }
}

void npgl_begin_frame(void)
{
   if (!g_np.session)
      return;
   /* The session captures local input (via capture_fn), runs the bounded
    * wait for remote inputs and publishes the immutable served states. It
    * is a no-op unless RUNNING, so the solo phase flows normally. */
   np_session_begin_frame(g_np.session, np_monotonic_us());
   /* Report this frame's input changes BEFORE rendering so the identity
    * correlator sees input-then-camera causality in order. */
   npgl_feed_identity_inputs();
}

void npgl_end_frame(void)
{
   if (!g_np.session)
      return;

   np_session_end_frame(g_np.session, np_monotonic_us());

   /* Log status transitions (cheap: string compare per frame). */
   {
      char buf[160];
      np_session_status_string(g_np.session, buf, sizeof(buf));
      if (strcmp(buf, g_np.last_status) != 0)
      {
         snprintf(g_np.last_status, sizeof(g_np.last_status), "%s", buf);
         npgl_log(RETRO_LOG_INFO, "%s\n", buf);
      }
   }

   /* Per-device viewport targeting decision (strictly gated; the default
    * outcome is always "keep original full-screen rendering"). */
   npgl_update_viewport_target();
}

void npgl_update_viewport_target(void)
{
   vp_detection_result_t det;
   npv_config_t cfg;

   vp_get_result(&det);
   cfg.experimental_optin = g_np.npv_optin;

   npv_evaluate(&det,
                np_session_state(g_np.session) == NP_STATE_RUNNING,
                np_session_local_slot(g_np.session),
                &cfg,
                vp_get_active_profile(),
                &g_np.npv_target);

   if (g_np.npv_last_reason != g_np.npv_target.reason &&
       (g_np.npv_last_reason == NULL ||
        (g_np.npv_target.reason && strcmp(g_np.npv_last_reason, g_np.npv_target.reason) != 0)))
   {
      g_np.npv_last_reason = g_np.npv_target.reason;
      if (g_np.npv_target.use_viewport)
         npgl_log(RETRO_LOG_INFO,
            "viewport target: player %d viewport (%d,%d %dx%d) - %s\n",
            g_np.npv_target.player_slot + 1,
            (int)g_np.npv_target.rect.x, (int)g_np.npv_target.rect.y,
            (int)g_np.npv_target.rect.width, (int)g_np.npv_target.rect.height,
            g_np.npv_target.reason);
      else
         npgl_log(RETRO_LOG_INFO, "viewport target: %s\n",
                  g_np.npv_target.reason ? g_np.npv_target.reason : "?");
   }

    /* Renderer-side isolation bridge: publish the gated decision to the
     * GLideN64 presentation hook (FrameBufferList::renderBuffer). DORMANT
     * unless use_viewport is true (VERIFIED profile + explicit opt-in + every
     * netplay_viewport gate). When not targeting a viewport the target is
     * cleared, so the renderer keeps the original full-screen path. The rect
     * is in VI output pixels; vp_get_output_size() supplies the matching VI
     * dimensions so the mapping is space-consistent. Same-thread contract:
     * netplay requires the Threaded Renderer disabled, so this (emulation
     * thread) and renderBuffer run on one thread. */
    if (g_np.npv_target.use_viewport)
    {
       vp_isolation_target_t iso;
       memset(&iso, 0, sizeof(iso));
       iso.active = true;
       iso.player_slot = g_np.npv_target.player_slot;
       iso.view_index = g_np.npv_target.view_index;
       iso.x = g_np.npv_target.rect.x;
       iso.y = g_np.npv_target.rect.y;
       iso.width = g_np.npv_target.rect.width;
       iso.height = g_np.npv_target.rect.height;
       vp_get_output_size(&iso.vi_width, &iso.vi_height);
       /* Session identity: queried only while actually publishing (rare). */
       if (g_np.session)
       {
          np_stats_t st;
          np_session_get_stats(g_np.session, &st);
          iso.session_id = st.session_id;
       }
       const vp_profile_t *prof = vp_get_active_profile();
       iso.profile_version = prof ? (uint32_t)prof->profile_version : 0u;
       /* Publisher-monotonic generation: vpi_publish() rejects stale or
        * duplicate generations, so an out-of-order target can never
        * overwrite a newer one. */
       iso.generation = ++g_np.npv_publish_gen;
       /* Every frame either publishes a FRESH fully-identified target or
        * clears: a failed publish (e.g. detection dims not available yet)
        * must never leave a stale target standing. */
       if (!vpi_publish(&iso))
          vpi_clear();
    }
    else
    {
       vpi_clear();
    }
}

void npgl_on_reset(void)
{
   if (!g_np.session)
      return;
   npgl_log(RETRO_LOG_WARN,
            "reset is not synchronized over netplay in v1; closing the "
            "session to avoid desync. All devices must reload the content "
            "to play together again.\n");
   npgl_teardown();
}

void npgl_shutdown(void)
{
   npgl_teardown();
}

bool mupen_netplay_serve_input(int port, uint32_t *buttons)
{
   if (!g_np.session)
      return false;
   return np_session_serve_input(g_np.session, port, buttons);
}

/* True when netplay governs `port` AND that port belongs to a REMOTE player.
 * The controller plugin uses this to suppress cross-device rumble: a remote
 * player's rumble must fire on THEIR device, never on this one. */
bool mupen_netplay_is_remote_port(int port)
{
   if (!g_np.session)
      return false;
   return np_session_is_remote_port(g_np.session, port);
}
