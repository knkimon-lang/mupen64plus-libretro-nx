/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64Plus-Next - viewport_isolation.h                                *
 *   Per-player renderer view isolation: target state + pure geometry.      *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

/*
 * Two responsibilities, kept separate on purpose:
 *
 *  1. TARGET STATE (bridge): the netplay glue stores the verified per-device
 *     isolation target here (only when ALL decision gates in
 *     netplay_viewport.c pass: explicit opt-in + running session + VERIFIED
 *     game profile + CONFIRMED split layout + layout match + valid slot
 *     mapping). The GLideN64 presentation hook reads it. Dormant by default:
 *     no verified profiles ship, so vpi_get_target() returns false and the
 *     renderer keeps its ORIGINAL full-screen path byte-identically.
 *
 *  2. PURE GEOMETRY (vpi_map_viewport): given the player's viewport rect (VI
 *     output pixels) and the normal full-screen source/destination blit
 *     coordinates, compute the isolated source rect (a crop of the framebuffer
 *     texture) and destination rect (the viewport's on-screen aspect fitted /
 *     letterboxed into the normal screen area). Allocation-free,
 *     deterministic, unit-testable without a GPU.
 *
 * Threading: like the rest of the viewport subsystem, the target state is
 * expected to be written (glue) and read (renderer) from the same thread.
 * Netplay requires the Threaded Renderer to be DISABLED, so during a session
 * the glue and the GLideN64 presentation hook run on the emulation thread;
 * the state is a plain struct with no locks.
 *
 * This is NOT a screenshot crop: the renderer samples the player's viewport
 * sub-rectangle out of the game's own already-composited framebuffer (with
 * its original projection / depth / per-viewport HUD intact) and expands it
 * to the device screen. See viewport/README.md and COMPATIBILITY.md.
 */

#ifndef VIEWPORT_ISOLATION_H
#define VIEWPORT_ISOLATION_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The verified viewport this device should render full-screen. Coordinates
 * and dimensions are in VI output pixels (the same space as the detection
 * result's viewports[] and netplay_viewport's npv_target_t.rect).
 *
 * Identity fields (session_id / view_index / profile_version / generation)
 * make the target self-describing so stale selections can be rejected and
 * audited: a target from a previous session, game, profile revision or
 * generation must never leak into a new context. */
typedef struct {
   bool     active;                  /* false => renderer keeps full screen */
   int      player_slot;             /* netplay slot 0-3 (diagnostics/logging) */
   int      view_index;              /* selected view identity: index into the
                                      * detection result's viewports[]; -1 unknown */
   uint32_t session_id;              /* netplay session this target belongs to */
   uint32_t profile_version;         /* profile generation/version used */
   uint32_t generation;              /* publisher-monotonic; stale publishes
                                      * (generation <= last accepted) are rejected */
   int32_t  x, y, width, height;     /* viewport rect in VI output pixels */
   uint32_t vi_width, vi_height;     /* VI output dimensions (rect's space) */
} vp_isolation_target_t;

/* --- target state (bridge) ------------------------------------------------ */

/* Store the target (copied). Pass active=false or NULL to clear. Legacy
 * entry point: accepts any generation (used by tests / direct callers). */
void vpi_set_target(const vp_isolation_target_t *target);

/* Stale-rejecting publish used by the netplay bridge: stores the target only
 * when t->generation is strictly greater than the last accepted generation
 * and t->active with valid identity/dimensions. Returns true when the target
 * was applied. vpi_clear() resets the generation baseline. */
bool vpi_publish(const vp_isolation_target_t *t);

void vpi_clear(void);
/* Copy the current target into *out (out->active reflects dormancy). */
bool vpi_get_target(vp_isolation_target_t *out);

/* --- renderer-side alignment preconditions (fail-safe) --------------------- */

/* Why the renderer declined to isolate (diagnostics; the hot path simply
 * keeps the normal full-screen presentation when this returns false). */
typedef enum {
   VPI_ALIGN_OK = 0,          /* isolation may proceed */
   VPI_ALIGN_INACTIVE,        /* no active target */
   VPI_ALIGN_STALE,           /* target lacks generation/dims (stale/incomplete) */
   VPI_ALIGN_INTERLACED,      /* interlaced output: normal path only */
   VPI_ALIGN_ORIGIN_OFFSET,   /* VI origin straddles the framebuffer (Xoffsets) */
   VPI_ALIGN_PARTIAL_SCANOUT, /* VI scans a sub-width: spaces not comparable */
   VPI_ALIGN_SPACE_MISMATCH   /* target VI space != current scanout VI space */
} vpi_alignment_reason_t;

/*
 * Pure decision function used by the GLideN64 presentation hook. Isolation
 * requires that the coordinate spaces provably align AT HOOK TIME:
 *   - an active, fully-identified target (generation > 0, VI dims > 0);
 *   - non-interlaced output;
 *   - no VI origin offsets (XoffsetLeft == XoffsetRight == 0);
 *   - full-width scanout (srcWidth == scanout VI width);
 *   - the target's VI reference width equals the current scanout VI width
 *     (catches stale/native-space dimensions and mid-session VI changes).
 * Any failure => keep the ORIGINAL full-screen rendering (never guess).
 */
vpi_alignment_reason_t vpi_check_alignment(const vp_isolation_target_t *t,
                                           bool interlaced,
                                           int32_t xoff_left,
                                           int32_t xoff_right,
                                           int32_t src_width,
                                           int32_t scanout_vi_width);

/* --- pure geometry (unit-testable, no state, no GL) ------------------------ */

/*
 * Map the player's viewport to isolated blit coordinates.
 *
 *   in_src[4]  = {x0,y0,x1,y1} normal source rect in FRAMEBUFFER TEXTURE
 *                pixels (the full VI-active region), i.e. GLideN64's
 *                srcCoord[].
 *   in_dst[4]  = {x0,y0,x1,y1} normal destination rect in WINDOW pixels
 *                (the full VI-active region), i.e. GLideN64's dstCoord[].
 *   vp_x/vp_y/vp_w/vp_h = the player's viewport rect in VI output pixels.
 *   vi_w/vi_h  = VI output dimensions (the space vp_* is expressed in).
 *   out_src[4], out_dst[4] = isolated rects (same units as in_src / in_dst).
 *
 * out_src crops in_src to the viewport's fractional position within the VI.
 * out_dst fits the viewport's ON-SCREEN aspect ratio (how large that sub-rect
 * appears within in_dst) into in_dst, centered, adding black letterbox/pillar
 * bars as needed - never stretching. Both outputs are clamped to be valid
 * (x1 > x0, y1 > y0) and inside their respective in_* rectangle.
 *
 * vi_w/vi_h <= 0 or a degenerate/empty viewport falls back to the normal
 * full-screen coordinates (out == in), so a bad target can never produce a
 * garbage blit.
 */
void vpi_map_viewport(const int32_t in_src[4], const int32_t in_dst[4],
                      int32_t vp_x, int32_t vp_y, int32_t vp_w, int32_t vp_h,
                      int32_t vi_w, int32_t vi_h,
                      int32_t out_src[4], int32_t out_dst[4]);

#ifdef __cplusplus
}
#endif

#endif /* VIEWPORT_ISOLATION_H */
