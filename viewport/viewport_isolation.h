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
 * result's viewports[] and netplay_viewport's npv_target_t.rect). */
typedef struct {
   bool     active;                  /* false => renderer keeps full screen */
   int      player_slot;             /* netplay slot 0-3 (diagnostics/logging) */
   int32_t  x, y, width, height;     /* viewport rect in VI output pixels */
   uint32_t vi_width, vi_height;     /* VI output dimensions (rect's space) */
} vp_isolation_target_t;

/* --- target state (bridge) ------------------------------------------------ */

/* Store the target (copied). Pass active=false or NULL to clear. */
void vpi_set_target(const vp_isolation_target_t *target);
void vpi_clear(void);
/* Copy the current target into *out (out->active reflects dormancy). */
bool vpi_get_target(vp_isolation_target_t *out);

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
