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

/* True when the layout represents a real multi-viewport split-screen. */
static bool npv_is_real_split(vp_layout_t layout)
{
   return layout == VP_LAYOUT_HORIZONTAL_2P ||
          layout == VP_LAYOUT_VERTICAL_2P   ||
          layout == VP_LAYOUT_QUAD_4P       ||
          layout == VP_LAYOUT_THREE_PLAYER;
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

   /* G3: verified profile required (mapping proven, not guessed). */
   if (profile == NULL || !profile->verified)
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

      out->use_viewport = true;
      out->player_slot = local_slot;
      out->reason = NPV_REASON_VIEWPORT_ACTIVE;
   }
}