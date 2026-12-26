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
 *    automatically at the end of every netplay frame).
 *  - npgl_get_viewport_target(): clean interface for a renderer/frontend to
 *    retrieve the current target. Returns true only when a verified,
 *    experimental per-player viewport target is active; otherwise the
 *    original full-screen rendering must be kept. The renderer-side
 *    presentation of the target rect is a separate, explicitly gated step
 *    (see viewport/README.md and viewport/COMPATIBILITY.md). */
void npgl_update_viewport_target(void);
bool npgl_get_viewport_target(npv_target_t *out);

#ifdef __cplusplus
}
#endif

#endif /* NETPLAY_GLUE_H */
