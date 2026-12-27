/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64Plus-Next - viewport_profiles.c                                *
 *   Per-game split-screen profile database.                               *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include <string.h>
#include "viewport_internal.h"

/* Maximum number of statically + dynamically registered profiles. */
#define VP_MAX_PROFILES 64

static vp_profile_t g_profiles[VP_MAX_PROFILES];
static unsigned     g_profile_count = 0;

void vp_profiles_init(void)
{
   g_profile_count = 0;
   memset(g_profiles, 0, sizeof(g_profiles));

   /*
    * Built-in profile table.
    *
    * IMPORTANT: profiles must only be added here after empirical verification
    * on real hardware / accurate emulation, and the compatibility matrix
    * (viewport/COMPATIBILITY.md) must be updated accordingly. The table is
    * intentionally empty by default: automatic runtime detection is the
    * supported default for every game, verified or not.
    *
    * Example (do not enable without verification):
    *
    * static const vp_profile_t example = {
    *    .crc1 = 0x12345678, .crc2 = 0x9ABCDEF0,
    *    .md5 = "exact-full-rom-md5",   (strongly preferred)
    *    .cartridge_id = 0,
    *    .layout = VP_LAYOUT_HORIZONTAL_2P, .viewport_count = 2,
    *    .viewports = { {0,0,320,239}, {0,240,320,239} },
    *    .player_to_viewport = {0, 1, VP_PLAYER_UNKNOWN, VP_PLAYER_UNKNOWN},
    *    .force_layout = false,
    *    .status = VP_PROFILE_VERIFIED, (only VERIFIED isolates)
    *    .profile_version = 1,
    *    .player_count = 2, .mode = 1,
    *    .coord_space = VP_COORD_VI_PIXELS,
    *    .hud_behavior = VP_HUD_PER_PLAYER,
    *    .aspect_behavior = VP_ASPECT_NATIVE,
    *    .dynamic_rules = 0,
    *    .version_match = 1, .version = 0,  (pin the revision)
    *    .note = "Validated <date> on <hardware>; evidence: <runbook ref>."
    * };
    * vp_profiles_register(&example);
    */
}

void vp_profiles_register(const vp_profile_t *profile)
{
   if (profile == NULL)
      return;
   if (g_profile_count >= VP_MAX_PROFILES)
      return; /* Drop silently; the detector falls back to automatic mode. */

   g_profiles[g_profile_count++] = *profile;

   /* Normalize wildcard fields. */
   vp_profile_t *p = &g_profiles[g_profile_count - 1];
   if (p->md5[0] == '\0')
      memset(p->md5, 0, sizeof(p->md5));
   /* Defensive: any player mapping that is not a valid viewport index is
    * treated as "unmapped". Note that 0 IS a valid viewport index, so it is
    * preserved; profile authors must set VP_PLAYER_UNKNOWN for players they
    * do not map (see viewport.h). */
   for (int i = 0; i < 4; ++i)
      if (p->player_to_viewport[i] >= VP_MAX_VIEWPORTS)
         p->player_to_viewport[i] = VP_PLAYER_UNKNOWN;
}

/* Match a profile against game info.
 *
 * Specificity order (most specific first):
 *   1. Exact MD5 match (ignores CRC/header differences) - strongest.
 *   2. CRC1 + CRC2 + cartridge_id match.
 *   3. CRC1 + CRC2 match (cartridge_id wildcard).
 *
 * A profile with md5 set only matches when the MD5 is identical. Wildcard
 * fields (0 / "") match anything.
 */
static bool profile_matches(const vp_profile_t *p, const vp_game_info_t *info)
{
   if (p == NULL || info == NULL)
      return false;

   /* Modified / homebrew ROMs: a CRC-only (or cartridge-only) match does NOT
    * prove that a hack/modified ROM behaves like the original - the header
    * CRC can match while the content differs. Only an exact full-ROM MD5
    * match is accepted for such ROMs. */
   if ((info->flags & (VP_GAME_FLAG_MODIFIED | VP_GAME_FLAG_HOMEBREW)) != 0)
   {
      if (p->md5[0] == '\0' || info->md5[0] == '\0' ||
          strcmp(p->md5, info->md5) != 0)
         return false;
   }

   /* Revision / region pins: when the profile pins a version or country, the
    * game must match exactly (a different revision may behave differently). */
   if (p->version_match != 0 && p->version != info->version)
      return false;
   if (p->country_match != 0 && p->country != info->country_code)
      return false;

   /* MD5 is the most specific key when present. */
   if (p->md5[0] != '\0')
   {
      if (info->md5[0] == '\0')
         return false;
      return strcmp(p->md5, info->md5) == 0;
   }

   /* CRC keys: a zero component is a wildcard. */
   if (p->crc1 != 0 && p->crc1 != info->crc1)
      return false;
   if (p->crc2 != 0 && p->crc2 != info->crc2)
      return false;
   /* If both CRCs are wildcard, require at least the cartridge id to match. */
   if (p->crc1 == 0 && p->crc2 == 0)
   {
      if (p->cartridge_id != 0 && p->cartridge_id != info->cartridge_id)
         return false;
      if (p->cartridge_id == 0)
         return false; /* Nothing to match on. */
   }
   else if (p->cartridge_id != 0 && p->cartridge_id != info->cartridge_id)
   {
      return false;
   }

   return true;
}

const vp_profile_t *vp_profiles_find(const vp_game_info_t *info)
{
   if (info == NULL)
      return NULL;

   /* First pass: prefer MD5-exact profiles. */
   for (unsigned i = 0; i < g_profile_count; ++i)
   {
      const vp_profile_t *p = &g_profiles[i];
      if (p->md5[0] != '\0' && profile_matches(p, info))
         return p;
   }
   /* Second pass: CRC / cartridge-id profiles. */
   for (unsigned i = 0; i < g_profile_count; ++i)
   {
      const vp_profile_t *p = &g_profiles[i];
      if (p->md5[0] == '\0' && profile_matches(p, info))
         return p;
   }
   return NULL;
}

unsigned vp_profiles_count(void)
{
   return g_profile_count;
}

/* Note: the public vp_profile_register() / vp_profile_find() /
 * vp_profile_count() wrappers live in viewport_api.c to avoid duplicate
 * symbols; they forward to the vp_profiles_* functions above. */
