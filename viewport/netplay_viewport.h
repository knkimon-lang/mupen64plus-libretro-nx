/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64Plus-Next - netplay_viewport.h                                  *
 *   Per-device viewport targeting for netplay (decision layer).             *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

/*
 * This module answers ONE question for the local device during a netplay
 * session:
 *
 *   "Should this device render the full game screen (default, original
 *    behavior) or a specific player's viewport expanded to full screen?"
 *
 * Safety rules enforced here (all gates must pass, otherwise the ORIGINAL
 * full-screen rendering is kept):
 *
 *   G1. Explicit experimental opt-in (netplay.conf: viewport_render=on).
 *       Default is OFF; no game is advertised as supported until its
 *       viewport mapping AND full-screen rendering were tested on real
 *       hardware/emulation (see viewport/COMPATIBILITY.md).
 *   G2. A netplay session is RUNNING and a local player slot is assigned.
 *   G3. The player->viewport mapping is VERIFIED: a verified game profile
 *       must exist for this game. Spatial ordering alone is never treated
 *       as proof of player identity.
 *   G4. Runtime detection is CONFIRMED for a real split-screen layout
 *       (2P/3P/4P) with at least 2 viewports. DYNAMIC/CUSTOM/UNKNOWN/
 *       PROVISIONAL never qualify. isolation_safe alone is NOT proof that
 *       renderer isolation would succeed; detection confidence and verified
 *       mapping capability are separate requirements (G3+G4).
 *   G5. The verified profile's expected layout MATCHES the currently
 *       detected layout. A profile never overrides reliable runtime
 *       evidence: if the game is momentarily rendering something else
 *       (menu, cutscene, different mode), fall back to full screen.
 *   G6. The profile maps the local slot to a valid viewport index.
 *
 * Geometry: the target rect comes from the LIVE detection result (runtime
 * truth) at the profile-verified viewport index; the profile's static rects
 * are only a fallback when detection provides none.
 *
 * This module is pure logic: no session, no renderer, no allocation. The
 * caller (netplay glue) feeds it the detection result + session state and
 * consumes the target decision. Renderer-side presentation of the target
 * rect is a separate, explicitly gated step (see README / COMPATIBILITY).
 */

#ifndef NETPLAY_VIEWPORT_H
#define NETPLAY_VIEWPORT_H

#include "viewport.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
   int        experimental_optin; /* viewport_render=on (G1); default 0 */
} npv_config_t;

typedef struct {
   bool       use_viewport;   /* false => keep ORIGINAL full-screen rendering */
   int        player_slot;    /* netplay slot 0-3 when use_viewport, else -1 */
   int        view_index;     /* selected view identity: index into the
                               * detection result's viewports[] (0-based);
                               * -1 when no viewport is targeted. Lets the
                               * renderer/bridge know EXACTLY which detected
                               * view was selected (never positional guessing). */
   vp_rect_t  rect;           /* target viewport in VI output pixels */
   const char *reason;        /* stable string: gate outcome (for logging) */
} npv_target_t;

/* Evaluate all gates and produce the target decision. Never fails; on any
 * gate failure the decision is full-screen with a descriptive reason. */
void npv_evaluate(const vp_detection_result_t *det,
                  int netplay_running,
                  int local_slot,
                  const npv_config_t *cfg,
                  const vp_profile_t *profile,
                  npv_target_t *out);

/* Reason codes (stable strings for logs/tests). */
#define NPV_REASON_FULLSCREEN_DEFAULT   "fullscreen-default"
#define NPV_REASON_GATE_OPTIN           "gate:experimental-optin-off"
#define NPV_REASON_GATE_NO_SESSION      "gate:no-active-netplay-session"
#define NPV_REASON_GATE_NO_SLOT         "gate:no-local-player-slot"
#define NPV_REASON_GATE_NO_PROFILE      "gate:no-verified-game-profile"
#define NPV_REASON_GATE_NOT_CONFIRMED   "gate:detection-not-confirmed"
#define NPV_REASON_GATE_NOT_SPLIT       "gate:layout-not-split-screen"
#define NPV_REASON_GATE_LAYOUT_MISMATCH "gate:profile-layout-mismatch"
#define NPV_REASON_GATE_NO_MAPPING      "gate:no-verified-mapping-for-slot"
#define NPV_REASON_GATE_IDENTITY_CONFLICT "gate:runtime-identity-conflict"
#define NPV_REASON_VIEWPORT_ACTIVE      "viewport-target-active"

#ifdef __cplusplus
}
#endif

#endif /* NETPLAY_VIEWPORT_H */
