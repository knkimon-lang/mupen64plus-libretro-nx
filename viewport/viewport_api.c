/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64Plus-Next - viewport_api.c                                     *
 *   Public API of the split-screen / viewport detection subsystem.         *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include <string.h>
#include <stdio.h>
#include "viewport_internal.h"
#include "viewport_isolation.h"

/* ------------------------------------------------------------------ */
/* Lifecycle                                                           */
/* ------------------------------------------------------------------ */

/* Reset all detector state to a neutral snapshot. The enabled flag and the
 * game identity (plus its cached profile) are preserved, so a core reset of
 * the same ROM does not lose identification. Profiles are managed separately
 * (vp_profiles_init). */
static void vp_state_reset(void)
{
   vp_state_t *s = &g_vp_state;
   bool enabled = s->enabled;
   vp_game_info_t game = s->game;
   bool game_info_set = s->game_info_set;
   const vp_profile_t *profile = s->profile;

   memset(s, 0, sizeof(*s));
   s->enabled = enabled;
   s->game = game;
   s->game_info_set = game_info_set;
   s->profile = profile;

   s->result.layout = VP_LAYOUT_UNKNOWN;
   s->result.status = VP_STATUS_UNKNOWN;
   s->result.viewport_count = 0;
   s->result.confidence = 0.0f;
   s->result.evidence = 0;
   s->result.isolation_safe = false;
   s->result.game = game;
   for (int i = 0; i < 4; ++i)
      s->result.player_to_viewport[i] = VP_PLAYER_UNKNOWN;
}

static bool g_vp_initialized = false;

/* One-time initialization: profiles + neutral state + enabled by default. */
void vp_init(void)
{
   vp_profiles_init();
   g_vp_state.enabled = true;
   vp_state_reset();
   g_vp_initialized = true;
}

/* Lazy initialization guard so the subsystem is safe even if the integrator
 * forgets to call vp_init() explicitly. Does not wipe registered profiles
 * once initialization has happened. */
void vp_ensure_init(void)
{
   if (!g_vp_initialized)
      vp_init();
}

void vp_reset(void)
{
   /* Per-ROM / per-reset reset: keep profiles and the enabled flag. */
   vp_ensure_init();
   vp_state_reset();
   /* A ROM change / core reset invalidates any renderer isolation target:
    * the previous game's viewport selection must never leak into a new
    * game or session (§4). Structural guarantee, independent of netplay
    * state - the bridge re-publishes only after fresh evidence. */
   vpi_clear();
}

void vp_set_enabled(bool enabled)
{
   vp_ensure_init();
   g_vp_state.enabled = enabled;
   if (!enabled)
   {
      /* Force a safe, neutral result when detection is turned off. */
      g_vp_state.result.layout = VP_LAYOUT_UNKNOWN;
      g_vp_state.result.status = VP_STATUS_UNKNOWN;
      g_vp_state.result.isolation_safe = false;
      g_vp_state.result.viewport_count = 0;
   }
}

bool vp_is_enabled(void)
{
   vp_ensure_init();
   return g_vp_state.enabled;
}

/* ------------------------------------------------------------------ */
/* Game identity                                                       */
/* ------------------------------------------------------------------ */

void vp_set_game_info(const vp_game_info_t *info)
{
   vp_state_t *s = &g_vp_state;
   vp_ensure_init();

   if (info == NULL)
   {
      s->game_info_set = false;
      s->profile = NULL;
      return;
   }

   s->game = *info;
   s->game_info_set = true;

   /* Derive stable id + flags. */
   vp_id_build(&s->game);

   /* Refresh the cached profile match for this game. */
   s->profile = vp_profiles_find(&s->game);

   /* Mirror the identity into the current result snapshot. */
   s->result.game = s->game;
}

void vp_get_game_info(vp_game_info_t *out)
{
   if (out == NULL)
      return;
   vp_ensure_init();
   *out = g_vp_state.game;
}

/* ------------------------------------------------------------------ */
/* Result retrieval                                                    */
/* ------------------------------------------------------------------ */

void vp_get_result(vp_detection_result_t *out)
{
   if (out == NULL)
      return;
   vp_ensure_init();
   *out = g_vp_state.result;
}

bool vp_isolation_safe(void)
{
   vp_ensure_init();
   return g_vp_state.result.isolation_safe;
}

void vp_get_output_size(uint32_t *width, uint32_t *height)
{
   vp_ensure_init();
   if (width)
      *width = g_vp_state.out_width;
   if (height)
      *height = g_vp_state.out_height;
}

/* ------------------------------------------------------------------ */
/* Profiles (public wrappers)                                          */
/* ------------------------------------------------------------------ */

void vp_profile_register(const vp_profile_t *profile)
{
   vp_profiles_register(profile);
}

const vp_profile_t *vp_profile_find(const vp_game_info_t *info)
{
   return vp_profiles_find(info);
}

const vp_profile_t *vp_get_active_profile(void)
{
   vp_ensure_init();
   return g_vp_state.profile;
}

unsigned vp_profile_count(void)
{
   return vp_profiles_count();
}

/* ------------------------------------------------------------------ */
/* Names / diagnostics                                                 */
/* ------------------------------------------------------------------ */

const char *vp_layout_name(vp_layout_t layout)
{
   switch (layout)
   {
      case VP_LAYOUT_NONE:          return "NONE";
      case VP_LAYOUT_HORIZONTAL_2P: return "HORIZONTAL_2P";
      case VP_LAYOUT_VERTICAL_2P:   return "VERTICAL_2P";
      case VP_LAYOUT_QUAD_4P:       return "QUAD_4P";
      case VP_LAYOUT_THREE_PLAYER:  return "THREE_PLAYER";
      case VP_LAYOUT_DYNAMIC:       return "DYNAMIC";
      case VP_LAYOUT_CUSTOM:        return "CUSTOM";
      case VP_LAYOUT_UNKNOWN:       return "UNKNOWN";
      default:                      return "UNKNOWN";
   }
}

const char *vp_layout_short(vp_layout_t layout)
{
   switch (layout)
   {
      case VP_LAYOUT_NONE:          return "1P";
      case VP_LAYOUT_HORIZONTAL_2P: return "2P-H";
      case VP_LAYOUT_VERTICAL_2P:   return "2P-V";
      case VP_LAYOUT_QUAD_4P:       return "4P";
      case VP_LAYOUT_THREE_PLAYER:  return "3P";
      case VP_LAYOUT_DYNAMIC:       return "DYN";
      case VP_LAYOUT_CUSTOM:        return "CST";
      case VP_LAYOUT_UNKNOWN:       return "UNK";
      default:                      return "UNK";
   }
}

const char *vp_status_name(vp_status_t status)
{
   switch (status)
   {
      case VP_STATUS_UNKNOWN:     return "UNKNOWN";
      case VP_STATUS_PROVISIONAL: return "PROVISIONAL";
      case VP_STATUS_CONFIRMED:   return "CONFIRMED";
      default:                    return "UNKNOWN";
   }
}

void vp_result_to_string(const vp_detection_result_t *r, char *buf,
                         unsigned buf_size)
{
   if (r == NULL || buf == NULL || buf_size == 0)
      return;

   if (r->viewport_count > 0 && r->layout != VP_LAYOUT_NONE)
   {
      snprintf(buf, buf_size,
               "game=%s layout=%s status=%s vps=%u conf=%.2f safe=%s",
               r->game.id, vp_layout_name(r->layout),
               vp_status_name(r->status), (unsigned)r->viewport_count,
               (double)r->confidence, r->isolation_safe ? "yes" : "no");
   }
   else
   {
      snprintf(buf, buf_size,
               "game=%s layout=%s status=%s conf=%.2f",
               r->game.id, vp_layout_name(r->layout),
               vp_status_name(r->status), (double)r->confidence);
   }
}
