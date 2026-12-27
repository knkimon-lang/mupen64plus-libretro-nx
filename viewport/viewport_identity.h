/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64Plus-Next - viewport_identity.h                                 *
 *   Evidence-based player<->view identity correlation.                     *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

/*
 * THE PROBLEM
 * -----------
 * A detected viewport is a rendered region - NOT a player. Position, draw
 * order, framebuffer alternation and HUD location are all forbidden as proof
 * of player identity (top-left-is-P1 and friends are assumptions, not
 * evidence). This module establishes the player->view association from
 * OBSERVED BEHAVIOUR instead:
 *
 *   When player P's controller input changes at frame F, the view whose
 *   camera (projection / model-view matrix) changes within a short window
 *   (F .. F+LAG-1) is *evidence* that P owns that view. Repeated,
 *   unambiguous, stable correlations promote the association to CANDIDATE
 *   with a bounded confidence score.
 *
 * RULES ENFORCED HERE
 * -------------------
 *  - Exactly-one-view-changed attribution: if two or more cameras change in
 *    the window (or none), the event is ambiguous and yields NO evidence.
 *  - Camera changes without a recent input change never create evidence
 *    (cutscenes, attract mode, menus cannot fabricate a mapping).
 *  - Input changes without an unambiguous camera response never create
 *    evidence.
 *  - A layout change (views appear/disappear beyond tolerance) INVALIDATES
 *    all accumulated evidence and candidates: a stale mapping can never
 *    survive into a different layout.
 *  - This module NEVER reports VERIFIED. VERIFIED status exists only in the
 *    profile system (§8) after human/hardware validation. Correlation output
 *    is CANDIDATE-grade evidence at best.
 *
 * BOUNDEDNESS / PERFORMANCE (§12)
 * -------------------------------
 *  - Fixed-size state (<=4 tracked views, <=4 slots, small counters).
 *  - No allocation, no unbounded histories, no per-frame matrix analysis
 *    beyond O(views) rect matching + hashing done by the caller.
 *  - Threading: same contract as the rest of the viewport subsystem (the
 *    plugin/emulation thread only; no internal locks).
 */

#ifndef VIEWPORT_IDENTITY_H
#define VIEWPORT_IDENTITY_H

#include <stdint.h>
#include <stdbool.h>
#include "viewport.h"

#ifdef __cplusplus
extern "C" {
#endif

#define VP_IDENTITY_MAX_VIEWS   VP_MAX_VIEWPORTS   /* 4 tracked views */
#define VP_IDENTITY_MAX_SLOTS   4                  /* player slots 0-3 */

/* Correlation tuning (fixed constants; documented, bounded). */
#define VP_IDENTITY_LAG_FRAMES    3   /* camera may react 0..2 frames after input */
#define VP_IDENTITY_CONFIRM       5   /* unambiguous events needed for CANDIDATE */
#define VP_IDENTITY_CONFLICT_MAX  1   /* tolerated support for a competing view */

/* Candidate mapping result (correlation-grade; never VERIFIED here). */
typedef struct {
   bool     has_candidate;  /* a stable candidate mapping exists for the slot */
   int      player_slot;    /* 0-3 */
   uint8_t  view_index;     /* index into the most recent observed view set */
   vp_rect_t rect;          /* the candidate view's latest rect (VI pixels),
                             * for consumers that must compare geometry rather
                             * than index spaces */
   uint8_t  confidence;     /* 0..100 (support-driven, saturated) */
   uint8_t  events;         /* supporting unambiguous events (saturated) */
   bool     verified;       /* ALWAYS false from correlation; VERIFIED is a
                             * profile-system status granted only after
                             * real-hardware/real-game validation. */
} vp_identity_mapping_t;

/* Full clear (ROM change / core reset / session-independent invalidation). */
void vp_identity_reset(void);

/*
 * Per-frame view observation - call ONCE per output frame, right after
 * vp_process_frame(), with the SAME normalized rects (VI output pixels) that
 * were fed to the detector, plus the per-rect camera hash:
 *
 *   rects[i]     - observed view rect i (0 <= i < count <= VP_MAX_VIEWPORTS).
 *   cam_hashes[i]- latest camera hash (FNV-1a over the projection/model-view
 *                  matrix loaded for view i this frame); 0 = no camera change
 *                  observed for view i this frame.
 *
 * Rects are matched to previously tracked views by geometric continuity
 * (center-distance / size tolerance), giving stable view identities across
 * frames even when the observation order shuffles. A significant layout
 * change invalidates accumulated evidence.
 */
void vp_identity_observe_views(const vp_rect_t *rects,
                               const uint32_t *cam_hashes,
                               uint8_t count);

/*
 * Report that player `slot`'s controller input state changed this frame
 * (`input_hash` differs from the last value reported for that slot). Starts
 * the correlation window for that slot. Call once per changed slot per frame,
 * BEFORE vp_identity_observe_views() for the same frame (the game consumes
 * inputs before it renders).
 */
void vp_identity_input_changed(int slot, uint32_t input_hash);

/* Current candidate mapping for `slot`; false when none exists / bad slot. */
bool vp_identity_get_mapping(int slot, vp_identity_mapping_t *out);

/* Diagnostics: number of views currently tracked. */
uint8_t vp_identity_view_count(void);

#ifdef __cplusplus
}
#endif

#endif /* VIEWPORT_IDENTITY_H */
