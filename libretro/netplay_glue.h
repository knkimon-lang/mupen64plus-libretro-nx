/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64Plus-Next - netplay_glue.h                                      *
 *   Glue between the libretro core and the local netplay subsystem.         *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#ifndef NETPLAY_GLUE_H
#define NETPLAY_GLUE_H

#include <stdbool.h>
#include <stdint.h>
#include "netplay_viewport.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Netplay modes (mirrors the "netplay-mode" core option). */
#define NPGL_MODE_DISABLED 0
#define NPGL_MODE_HOST     1
#define NPGL_MODE_CLIENT   2

/* ---------------------------------------------------------------------------
 * ADAPTER CONTRACT (see docs/ROADMAP.md P2): this header is the stable
 * boundary between the frontend/emulator side and the emulator-independent
 * netplay core (netplay/). Exactly these integration points cross it:
 *
 *  1. LIFECYCLE   npgl_set_mode (core options) and npgl_on_rom_loaded /
 *                 npgl_on_reset / npgl_shutdown - frontend thread, once per
 *                 load/reset/unload; the glue creates, owns and destroys the
 *                 single session instance here (socket binding happens at
 *                 create; the transport is non-blocking by contract).
 *  2. FRAME BEGIN npgl_begin_frame - emulation/frontend thread, once per
 *                 frame inside retro_run BEFORE the core executes. It
 *                 captures the local controller (via the session's
 *                 capture_fn -> mupen_input_capture_raw), runs the BOUNDED
 *                 pacing wait for missing remote inputs (may block up to
 *                 max_stall_us per missing remote slot - intentional), and
 *                 publishes the immutable per-frame served states.
 *  3. FRAME END   npgl_end_frame - same thread, once per frame; non-blocking
 *                 I/O + bounded housekeeping + viewport-target publish.
 *  4. INPUT SERVE mupen_netplay_serve_input - called by the controller input
 *                 plugin on every game controller read (several times per
 *                 frame); never blocks, never allocates.
 *  5. REMOTE PORT mupen_netplay_is_remote_port - same frequency as (4);
 *                 never blocks (cross-device rumble suppression).
 *  6. VIEWPORT    npgl_update_viewport_target - called from npgl_end_frame;
 *                 re-evaluates the gated decision and publishes it to the
 *                 renderer via vpi_publish()/vpi_clear() (viewport/). The
 *                 renderer queries the published target with vpi_get_target()
 *                 - it does NOT use this header.
 *
 * THREADING OWNERSHIP: the netplay core is single-threaded by design (no
 * mutexes/atomics anywhere in netplay/ or this glue). Every function above
 * runs on the emulation/frontend thread. Netplay requires the Threaded
 * Renderer DISABLED (enforced in npgl_on_rom_loaded), so the GLideN64
 * presentation hooks share that same thread. No other thread may call any
 * function in this header while a session exists.
 *
 * OWNERSHIP/CLEANLINESS: the glue owns exactly one session instance;
 * npgl_on_reset/npgl_shutdown close+destroy it and every teardown clears the
 * published renderer target, so state can never leak across games.
 * --------------------------------------------------------------------------- */

/* Set the requested mode (from core options). Applied on next ROM load. */
void npgl_set_mode(int mode);
int  npgl_get_mode(void);

/* Called after the ROM is loaded and identified (ROM_SETTINGS/ROM_HEADER
 * valid). Creates and starts the session when the mode is host/client.
 * Safe to call when disabled (no-op). Idempotent: closes any existing
 * session first. */
void npgl_on_rom_loaded(void);

/* Per-frame hooks around the emulation step in retro_run:
 *  - begin: captures the local controller state, runs the bounded wait for
 *    remote inputs and publishes the immutable per-frame served states.
 *  - end:   flushes our input packet, polls the network, housekeeping and
 *    status logging.
 * Both are cheap no-ops when no session is active. */
void npgl_begin_frame(void);
void npgl_end_frame(void);

/* Called on core reset: a reset is NOT synchronized between devices, so the
 * session is closed with a warning (v1 limitation). */
void npgl_on_reset(void);

/* Called on content unload / core deinit. */
void npgl_shutdown(void);

/* True when a netplay session exists and is currently in lockstep. */
bool npgl_active(void);

/* Input-path hook used by the controller input plugin:
 * returns true when netplay governs `port` (0-3) for the frame being
 * served, filling *buttons with the immutable per-frame state (possibly
 * NEUTRAL). Returns false when local input must be read normally. */
bool mupen_netplay_serve_input(int port, uint32_t *buttons);

/* True when netplay governs `port` AND it belongs to a REMOTE player. Used
 * to suppress cross-device rumble (a remote player's rumble fires on their
 * device, never on this one). */
bool mupen_netplay_is_remote_port(int port);

/* Per-device viewport targeting (decision layer only):
 *  - npgl_update_viewport_target(): re-evaluates the gated decision (called
 *    automatically at the end of every netplay frame) and publishes it to
 *    the renderer via vpi_publish()/vpi_clear(). Returns true only when a
 *    verified, experimental per-player viewport target is active; otherwise
 *    the original full-screen rendering must be kept. The renderer-side
 *    presentation of the target rect is a separate, explicitly gated step
 *    (see viewport/README.md and viewport/COMPATIBILITY.md).
 *
 * NOTE (audit F13, resolved in P2): the former npgl_get_viewport_target()
 * getter was removed as dead code - a full-tree search found zero code
 * consumers. The renderer queries the authoritative published state through
 * vpi_get_target() (viewport/viewport_isolation.h); frontends can do the
 * same or use np_session_get_stats(). */
void npgl_update_viewport_target(void);

#ifdef __cplusplus
}
#endif

#endif /* NETPLAY_GLUE_H */
