/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64Plus-Next - netplay_viewport.c                                  *
 *   Per-device viewport targeting for netplay (decision layer).             *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include <string.h>
#include "netplay_viewport.h"
#include "viewport_identity.h"

/* True when the layout represents a real multi-viewport split-screen. */
static bool npv_is_real_split(vp_layout_t layout)
{
   return layout == VP_LAYOUT_HORIZONTAL_2P ||
          layout == VP_LAYOUT_VERTICAL_2P   ||
          layout == VP_LAYOUT_QUAD_4P       ||
          layout == VP_LAYOUT_THREE_PLAYER;
}

/* True when two rects cover substantially the same screen region: their
 * intersection is at least half of the smaller rect's area. Used to compare
 * runtime identity evidence against the profile-mapped viewport GEOMETRICALLY
 * (robust across index-space differences between the detection feed and the
 * final result set). */
static bool npv_rects_substantially_overlap(const vp_rect_t *a,
                                            const vp_rect_t *b)
{
   if (a == NULL || b == NULL || a->width <= 0 || a->height <= 0 ||
       b->width <= 0 || b->height <= 0)
      return false;
   int32_t ax0 = a->x, ay0 = a->y;
   int32_t ax1 = a->x + a->width, ay1 = a->y + a->height;
   int32_t bx0 = b->x, by0 = b->y;
   int32_t bx1 = b->x + b->width, by1 = b->y + b->height;
   int32_t x0 = ax0 > bx0 ? ax0 : bx0;
   int32_t y0 = ay0 > by0 ? ay0 : by0;
   int32_t x1 = ax1 < bx1 ? ax1 : bx1;
   int32_t y1 = ay1 < by1 ? ay1 : by1;
   if (x1 <= x0 || y1 <= y0)
      return false;
   int32_t inter = (x1 - x0) * (y1 - y0);
   int32_t area_a = a->width * a->height;
   int32_t area_b = b->width * b->height;
   int32_t smaller = area_a < area_b ? area_a : area_b;
   return smaller > 0 && inter * 2 >= smaller;
}

void npv_evaluate(const vp_detection_result_t *det,
                  int netplay_running,
                  int local_slot,
                  const npv_config_t *cfg,
                  const vp_profile_t *profile,
                  npv_target_t *out)
{
   if (out == NULL)
      return;

   /* Default: original full-screen rendering. */
   out->use_viewport = false;
   out->player_slot = -1;
   out->view_index = -1;
   memset(&out->rect, 0, sizeof(out->rect));
   out->reason = NPV_REASON_FULLSCREEN_DEFAULT;

   /* G1: explicit experimental opt-in. */
   if (cfg == NULL || !cfg->experimental_optin)
   {
      out->reason = NPV_REASON_GATE_OPTIN;
      return;
   }

   /* G2: active netplay session with a local slot. */
   if (!netplay_running)
   {
      out->reason = NPV_REASON_GATE_NO_SESSION;
      return;
   }
   if (local_slot < 0 || local_slot > 3) /* netplay slots are 0-3 */
   {
      out->reason = NPV_REASON_GATE_NO_SLOT;
      return;
   }

   /* G3: a VERIFIED profile is required (mapping proven on real
    * hardware/game, not guessed). DETECTED / CANDIDATE / UNSUPPORTED /
    * INVALIDATED never enable isolation. */
   if (!vp_profile_is_verified(profile))
   {
      out->reason = NPV_REASON_GATE_NO_PROFILE;
      return;
   }

   /* G4: detection CONFIRMED for a real split-screen layout. */
   if (det == NULL || det->status != VP_STATUS_CONFIRMED)
   {
      out->reason = NPV_REASON_GATE_NOT_CONFIRMED;
      return;
   }
   if (!npv_is_real_split(det->layout) || det->viewport_count < 2)
   {
      out->reason = NPV_REASON_GATE_NOT_SPLIT;
      return;
   }
   if (!det->isolation_safe)
   {
      /* Consistency guard: a confirmed real split must be isolation-safe;
       * if it is not, something is off - keep full screen. */
      out->reason = NPV_REASON_GATE_NOT_CONFIRMED;
      return;
   }

   /* G5: profile layout must match the live detection (runtime evidence
    * wins; never force a stale/other layout). */
   if (profile->layout != det->layout)
   {
      out->reason = NPV_REASON_GATE_LAYOUT_MISMATCH;
      return;
   }

   /* G6: profile must map the local slot to a valid viewport index. */
   {
      uint8_t vp_index = profile->player_to_viewport[local_slot];
      if (vp_index == VP_PLAYER_UNKNOWN || vp_index >= det->viewport_count)
      {
         out->reason = NPV_REASON_GATE_NO_MAPPING;
         return;
      }

      /* Geometry: live detection rect at the verified index; profile rect
       * as fallback when detection provides none. */
      if (det->viewports[vp_index].width > 0 &&
          det->viewports[vp_index].height > 0)
      {
         out->rect = det->viewports[vp_index];
      }
      else if (vp_index < profile->viewport_count &&
               profile->viewports[vp_index].width > 0 &&
               profile->viewports[vp_index].height > 0)
      {
         out->rect = profile->viewports[vp_index];
      }
      else
      {
         out->reason = NPV_REASON_GATE_NO_MAPPING;
         return;
      }

      /* G7: runtime identity evidence must not contradict the verified
       * profile. If behavioural correlation holds a stable CANDIDATE for the
       * local slot whose view does not substantially overlap the
       * profile-mapped viewport, the evidence disagrees: runtime wins and we
       * keep full screen (never isolate on a contested mapping). */
      {
         vp_identity_mapping_t idm;
         if (vp_identity_get_mapping(local_slot, &idm) && idm.has_candidate)
         {
            if (!npv_rects_substantially_overlap(&idm.rect, &out->rect))
            {
               out->reason = NPV_REASON_GATE_IDENTITY_CONFLICT;
               return;
            }
         }
      }

      out->use_viewport = true;
      out->player_slot = local_slot;
      out->view_index = (int)vp_index;
      out->reason = NPV_REASON_VIEWPORT_ACTIVE;
   }
}
