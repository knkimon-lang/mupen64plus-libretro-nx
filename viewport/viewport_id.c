/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64Plus-Next - viewport_id.c                                     *
 *   Game identification for the split-screen / viewport detection.        *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include <string.h>
#include <stdio.h>
#include "viewport_internal.h"

/* Advanced Homebrew ROM header magic (https://n64brew.dev/wiki/ROM_Header). */
#define VP_CARTRIDGE_ID_HOMEbrew 0x4445u

/* Marker appended by mupen64plus-core's rom.c when a ROM is not in the DB. */
static const char VP_UNKNOWN_ROM_MARKER[] = "(unknown rom)";

const char *vp_id_country_name(uint8_t country_code)
{
   switch (country_code)
   {
      case 0x01: return "JP";
      case 0x02: return "US"; /* NTSC */
      case 0x03: return "DE";
      case 0x04: return "FR";
      case 0x05: return "ES";
      case 0x06: return "IT";
      case 0x07: return "NL";
      case 0x08: return "ZH"; /* Chinese */
      case 0x09: return "KO";
      case 0x0A: return "TW";
      case 0x0B: return "EN"; /* English / PAL */
      case 0x0C: return "PAL";
      case 0x10: return "PT";
      case 0x11: return "BR";
      default:   return "??";
   }
}

/* Trim trailing whitespace in place (ROM names are space padded). */
static void trim_right(char *s)
{
   size_t n = strlen(s);
   while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t'))
      s[--n] = '\0';
}

/* Build a stable, human-usable game identifier.
 *
 * Priority:
 *   1. Database good name (most meaningful, stable across revisions).
 *   2. "CRC1:CRC2" hex form (stable for retail headers, unique enough).
 *   3. MD5 prefix (last resort for header-less / corrupt-CRC ROMs).
 *
 * The identifier is used as the profile lookup key and for logging. It is
 * deliberately derived from stable identifiers rather than the raw title so
 * that small title differences (translations, revisions) still group, while
 * genuinely different games do not collide.
 */
void vp_id_build(vp_game_info_t *info)
{
   char goodname[256];
   uint32_t flags = VP_GAME_FLAG_NONE;

   if (info == NULL)
      return;

   trim_right(info->name);
   memcpy(goodname, info->goodname, sizeof(goodname));
   goodname[sizeof(goodname) - 1] = '\0';
   trim_right(goodname);

   /* Region / revision bookkeeping. */
   if (info->version != 0)
      flags |= VP_GAME_FLAG_REVISION;

   /* Homebrew detection via the advanced header magic. */
   if (info->cartridge_id == VP_CARTRIDGE_ID_HOMEbrew)
      flags |= VP_GAME_FLAG_HOMEBREW;

   /* Database presence / modification detection.
    *
    * db_match is supplied by the core:
    *   0 = no database entry matched (unknown / homebrew / unsupported ROM)
    *   1 = matched by CRC only  -> header claims a known game but the full
    *       ROM MD5 differs => modified ROM / ROM hack / bad dump.
    *   2 = matched by MD5       -> exact known retail image.
    */
   if (info->db_match == 0 || goodname[0] == '\0' ||
       strstr(goodname, VP_UNKNOWN_ROM_MARKER) != NULL)
   {
      flags |= VP_GAME_FLAG_UNKNOWN_DB;
   }
   else if (info->db_match == 1)
   {
      /* CRC matched but MD5 did not: modified / hacked ROM. */
      flags |= VP_GAME_FLAG_MODIFIED;
   }

   info->flags = flags;

   /* Build the stable identifier string. */
   if (goodname[0] != '\0' && strstr(goodname, VP_UNKNOWN_ROM_MARKER) == NULL)
   {
      /* Good name available: use it, optionally annotating region/revision. */
      const char *region = vp_id_country_name(info->country_code);
      int has_region = (info->country_code != 0 && strcmp(region, "??") != 0);
      int has_rev    = (info->version != 0);

      if (has_region || has_rev)
      {
         if (has_region && has_rev)
            snprintf(info->id, sizeof(info->id), "%s [%s r%u]",
                     goodname, region, (unsigned)info->version);
         else if (has_region)
            snprintf(info->id, sizeof(info->id), "%s [%s]", goodname, region);
         else
            snprintf(info->id, sizeof(info->id), "%s [r%u]",
                     goodname, (unsigned)info->version);
      }
      else
      {
         snprintf(info->id, sizeof(info->id), "%s", goodname);
      }
   }
   else if (info->crc1 != 0 || info->crc2 != 0)
   {
      snprintf(info->id, sizeof(info->id), "N64-%08X-%08X",
               (unsigned)info->crc1, (unsigned)info->crc2);
   }
   else if (info->md5[0] != '\0')
   {
      snprintf(info->id, sizeof(info->id), "MD5-%.8s", info->md5);
   }
   else
   {
      snprintf(info->id, sizeof(info->id), "UNKNOWN-ROM");
   }
}