/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64Plus-Next - viewport.h                                          *
 *   N64 Game Identification & Split-Screen / Viewport Detection            *
 *                                                                         *
 *   Copyright (C) 2026 Mupen64Plus-Next contributors                      *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 *   This program is distributed in the hope that it will be useful,       *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
 *   GNU General Public License for more details.                          *
 *                                                                         *
 *   You should have received a copy of the GNU General Public License     *
 *   along with this program; if not, write to the                         *
 *   Free Software Foundation, Inc.,                                       *
 *   51 Franklin Street, Fifth Floor, Boston, MA 02110-1301, USA.          *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

/*
 * viewport.h - Public interface of the N64 split-screen / viewport detection
 * subsystem.
 *
 * Design goals (see viewport/README.md for the full architecture):
 *   - Identify the running game from stable identifiers (CRC1/CRC2, MD5,
 *     internal name, region/revision) and distinguish retail / modified /
 *     homebrew / revision variants.
 *   - Classify the current framebuffer layout into one of the categories
 *     below using *correlated* graphics-pipeline signals (scissor tiling,
 *     gSP viewport, display-list count, projection splits, temporal
 *     stability), never a single heuristic.
 *   - Expose a CONFIRMED / PROVISIONAL / UNKNOWN operational state. The
 *     renderer must keep its original behavior unless the state is
 *     CONFIRMED and isolation_safe is true.
 *   - Be a pure-logic, dependency-free module so it can be compiled and unit
 *     tested without the emulator, the video plugin or a GPU.
 *
 * Threading: all vp_* functions are expected to be called from the same
 * thread that drives the video plugin (the RSP / plugin command thread in
 * Mupen64Plus-Next). The module keeps no internal locks; callers must not
 * invoke it concurrently from multiple threads.
 */

#ifndef VIEWPORT_H
#define VIEWPORT_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Layout classification                                              */
/* ------------------------------------------------------------------ */

typedef enum {
   VP_LAYOUT_NONE = 0,        /* No split-screen: single full-screen viewport. */
   VP_LAYOUT_HORIZONTAL_2P,   /* Two viewports stacked vertically (top/bottom). */
   VP_LAYOUT_VERTICAL_2P,     /* Two viewports arranged horizontally (left/right). */
   VP_LAYOUT_QUAD_4P,         /* Four independent viewport regions (2x2 grid). */
   VP_LAYOUT_THREE_PLAYER,    /* Three active viewports. */
   VP_LAYOUT_DYNAMIC,         /* Layout changes during gameplay. */
   VP_LAYOUT_CUSTOM,          /* Non-standard viewport arrangement. */
   VP_LAYOUT_UNKNOWN          /* Insufficient evidence. */
} vp_layout_t;

/* ------------------------------------------------------------------ */
/* Operational status                                                  */
/* ------------------------------------------------------------------ */

typedef enum {
   VP_STATUS_UNKNOWN = 0,     /* Insufficient evidence - DO NOT alter rendering. */
   VP_STATUS_PROVISIONAL,     /* Potential split-screen; more observations needed. */
   VP_STATUS_CONFIRMED        /* Sufficient evidence for safe viewport isolation. */
} vp_status_t;

/* ------------------------------------------------------------------ */
/* Evidence signal flags (bitmask in vp_detection_result_t::evidence)  */
/* ------------------------------------------------------------------ */

#define VP_EV_SCISSOR_TILING     (1u << 0)  /* 2-4 large, non-overlapping viewports tile the output. */
#define VP_EV_TEMPORAL_STABILITY (1u << 1)  /* Layout stable across many consecutive frames. */
#define VP_EV_GRID_ALIGNED       (1u << 2)  /* Viewports form an aligned, near-equal grid. */
#define VP_EV_MULTI_DL           (1u << 3)  /* Display-list count corroborates the viewport count. */
#define VP_EV_GSP_VIEWPORT       (1u << 4)  /* gSP viewport rectangle corroborates a split layout. */
#define VP_EV_PROFILE_MATCH      (1u << 5)  /* A per-game profile exists for this game. */
#define VP_EV_COLOR_IMAGE_SPLIT  (1u << 6)  /* Multiple color-image targets / regions observed. */
#define VP_EV_PROJECTION_SPLIT   (1u << 7)  /* Multiple distinct projection matrices observed. */
#define VP_EV_PROFILE_FORCED     (1u << 8)  /* A verified compatibility profile forced the layout. */

/* ------------------------------------------------------------------ */
/* Geometry                                                            */
/* ------------------------------------------------------------------ */

#define VP_MAX_VIEWPORTS 4

/* Maximum number of candidate rectangles the video plugin may report per
 * frame. Larger than VP_MAX_VIEWPORTS so that full-screen clears, HUDs and
 * overlays can be present alongside the real viewports; the subsystem filters
 * these down to at most VP_MAX_VIEWPORTS gameplay viewports. */
#define VP_MAX_INPUT_RECTS 16

typedef struct {
   int32_t x, y;          /* Top-left corner, in output (VI) pixels. */
   int32_t width, height; /* Size, in output (VI) pixels. */
} vp_rect_t;

/* ------------------------------------------------------------------ */
/* Game identity                                                       */
/* ------------------------------------------------------------------ */

/* Bits for vp_game_info_t::flags. Computed by vp_set_game_info() from the
 * supplied identifiers plus an optional database-match hint from the core. */
#define VP_GAME_FLAG_NONE        0u
#define VP_GAME_FLAG_UNKNOWN_DB  (1u << 0)  /* Not present in the game database. */
#define VP_GAME_FLAG_MODIFIED    (1u << 1)  /* Header CRC matches a known game but content differs (hack/modified). */
#define VP_GAME_FLAG_HOMEBREW    (1u << 2)  /* Advanced homebrew header (Cartridge_ID == 0x4445). */
#define VP_GAME_FLAG_REVISION    (1u << 3)  /* A specific revision/version is recorded. */

typedef struct {
   uint32_t crc1;                /* ROM header CRC1 (big-endian host order). */
   uint32_t crc2;                /* ROM header CRC2. */
   char     name[21];            /* Internal ROM name (NUL terminated). */
   char     goodname[256];       /* Database good name ("" if unknown). */
   char     md5[33];             /* Full-ROM MD5, lowercase hex ("" if unknown). */
   uint16_t cartridge_id;        /* Game serial / cartridge ID. */
   uint8_t  country_code;        /* Region code from the header. */
   uint8_t  version;             /* Revision / version from the header. */
   uint8_t  db_match;            /* 0 = no DB hit, 1 = CRC-only hit, 2 = MD5 hit. */
   uint32_t flags;               /* VP_GAME_FLAG_* (filled by the subsystem). */
   char     id[64];              /* Stable game identifier (filled by the subsystem). */
} vp_game_info_t;

/* ------------------------------------------------------------------ */
/* Detection result                                                    */
/* ------------------------------------------------------------------ */

typedef struct {
   vp_layout_t    layout;                 /* Current layout classification. */
   vp_status_t    status;                 /* Operational state. */
   uint8_t        viewport_count;         /* Number of active viewports (1 for NONE). */
   vp_rect_t      viewports[VP_MAX_VIEWPORTS]; /* Viewport rectangles (output pixels). */
   uint8_t        player_to_viewport[4];  /* player i -> viewport index; 0xFF = unknown. */
   float          confidence;             /* 0.0 .. 1.0 confidence in the classification. */
   uint32_t       evidence;               /* Bitmask of VP_EV_* signals. */
   uint64_t       last_update_frame;      /* Frame counter at the last result update. */
   uint64_t       frame_counter;          /* Total frames processed since reset. */
   vp_game_info_t game;                   /* Identified game. */
   bool           isolation_safe;         /* true only when splitting is safe. */
} vp_detection_result_t;

#define VP_PLAYER_UNKNOWN 0xFFu

/* ------------------------------------------------------------------ */
/* Frame input (filled by the video plugin each output frame)          */
/* ------------------------------------------------------------------ */

/*
 * The video plugin is responsible for collecting the raw per-pass signals
 * during the frame and presenting an aggregated summary here. This keeps the
 * hot path cheap: the subsystem performs O(rects) classification and O(1)
 * temporal tracking per frame, with no pixel access and no allocation.
 */
typedef struct {
   /* Distinct candidate rectangles observed this frame, in output (VI) pixel
    * coordinates. May include full-screen clears, HUDs and overlays in
    * addition to the real viewports; the subsystem filters and classifies
    * them. Up to VP_MAX_INPUT_RECTS entries are inspected. */
   uint8_t   rect_count;
   vp_rect_t rects[VP_MAX_INPUT_RECTS];

   /* Output framebuffer (VI) dimensions in pixels. Used to compute area
    * fractions and to normalize coordinates. 0 means "unknown". */
   uint32_t  out_width;
   uint32_t  out_height;

   /* Number of display lists executed during this frame. */
   uint32_t  dlist_count;

   /* Number of distinct color-image (framebuffer) addresses targeted. */
   uint8_t   color_image_count;

   /* Number of distinct projection matrices observed (per player pass). */
   uint8_t   projection_count;

   /* True if the gSP viewport was explicitly set to a non-default rectangle
    * during this frame (corroborating signal). */
   bool      gsp_viewport_set;

   /* Monotonic frame counter supplied by the caller (e.g. VI frame count). */
   uint64_t  frame;

   /* True when out_width/out_height are genuine VI OUTPUT PIXELS (the same
    * space as rects[] after normalization and as vp_detection_result_t.
    * viewports[]). When false (unknown VI size / degenerate union), the
    * dimensions are in the fed rects' native space and MUST NOT be treated
    * as VI pixels - the subsystem then only uses them for internal area
    * normalization and never persists them as the game's VI reference size. */
   bool      dims_are_vi_space;
} vp_frame_input_t;

/* ------------------------------------------------------------------ */
/* Lifecycle                                                           */
/* ------------------------------------------------------------------ */

/* Initialize / reset all detector state. vp_reset() is called automatically
 * on ROM load and core reset; vp_init() is for one-time setup. */
void vp_init(void);
void vp_reset(void);

/* Enable / disable detection. When disabled the detector keeps producing a
 * NONE/UNKNOWN result and never marks anything isolation_safe. Detection is
 * enabled by default. */
void     vp_set_enabled(bool enabled);
bool     vp_is_enabled(void);

/* ------------------------------------------------------------------ */
/* Game identity                                                       */
/* ------------------------------------------------------------------ */

/* Provide the game identity (call once after the ROM is loaded, before the
 * first frame). The subsystem derives vp_game_info_t::flags and ::id. */
void vp_set_game_info(const vp_game_info_t *info);
void vp_get_game_info(vp_game_info_t *out);

/* ------------------------------------------------------------------ */
/* Detection                                                           */
/* ------------------------------------------------------------------ */

/* Process one output frame. Call once per rendered frame with the aggregated
 * frame summary. This is the only per-frame entry point. */
void vp_process_frame(const vp_frame_input_t *in);

/* Retrieve the current detection result. Safe to call at any time; returns a
 * stable snapshot (NONE/UNKNOWN before enough evidence is gathered). */
void vp_get_result(vp_detection_result_t *out);

/* True if the current result permits safe per-viewport isolation. This is the
 * single boolean a frontend / renderer should consult before cropping or
 * re-targeting a viewport. */
bool vp_isolation_safe(void);

/* Output (VI) dimensions of the most recent processed frame, in the SAME pixel
 * space as vp_detection_result_t.viewports[]. 0 = unknown (no frame yet). The
 * netplay isolation bridge uses this so a viewport rect and its VI reference
 * dimensions are always expressed consistently. */
void vp_get_output_size(uint32_t *width, uint32_t *height);

/* ------------------------------------------------------------------ */
/* Profiles                                                            */
/* ------------------------------------------------------------------ */

/*
 * Profile validation status (the lifecycle of knowledge about a game):
 *
 *   DETECTED     - runtime detection suggests this layout for this game; no
 *                  human evidence. Never enables isolation.
 *   CANDIDATE    - a mapping was correlated by runtime behavioural evidence
 *                  (viewport_identity) or documented externally, but NOT yet
 *                  validated on real hardware/emulation. Never enables
 *                  isolation.
 *   VERIFIED     - empirically verified per the rules below; the ONLY status
 *                  that may enable per-player isolation (and only together
 *                  with every other decision gate).
 *   UNSUPPORTED  - explicitly determined unable to isolate safely; permanent
 *                  full-screen for this game.
 *   INVALIDATED  - previously VERIFIED but the evidence is now stale or
 *                  contradicted (layout changed, revision differs); must be
 *                  re-validated. Never enables isolation.
 *
 * A VERIFIED profile MUST carry, at minimum: exact ROM identity (MD5 strongly
 * preferred; CRC+revision acceptable for retail revisions), game mode, player
 * count, verified view count, player-slot->view mapping, coordinate-space
 * description, HUD behavior, aspect-ratio behavior, dynamic layout rules,
 * evidence/validation notes (note[]) and a profile_version. A CRC-only match
 * is NOT sufficient for a modified/hacked ROM or an unrecorded revision:
 * profiles never match MODIFIED/HOMEBREW games except by exact full-ROM MD5
 * (enforced in vp_profiles_find). No profile becomes VERIFIED merely because
 * unit tests pass - validation is a real-hardware/real-game act recorded in
 * viewport/COMPATIBILITY.md.
 */
typedef enum {
   VP_PROFILE_DETECTED = 0, /* zero-init default: detection-grade, unverified */
   VP_PROFILE_CANDIDATE,
   VP_PROFILE_VERIFIED,
   VP_PROFILE_UNSUPPORTED,
   VP_PROFILE_INVALIDATED
} vp_profile_status_t;

/* Coordinate-space descriptions for vp_profile_t::coord_space. */
#define VP_COORD_VI_PIXELS      0  /* viewports[] in VI output pixels (default) */
#define VP_COORD_NATIVE_RDP     1  /* reserved: native RDP units */

/* HUD behavior codes for vp_profile_t::hud_behavior. */
#define VP_HUD_UNKNOWN          0
#define VP_HUD_PER_PLAYER       1  /* HUD drawn inside each player viewport */
#define VP_HUD_SHARED_OVERLAY   2  /* HUD drawn over the whole screen */
#define VP_HUD_NONE             3

/* Aspect behavior codes for vp_profile_t::aspect_behavior. */
#define VP_ASPECT_UNKNOWN       0
#define VP_ASPECT_NATIVE        1  /* viewport aspect == output aspect */
#define VP_ASPECT_LETTERBOXED   2  /* viewport contains black bars */

/* Dynamic layout rule bits for vp_profile_t::dynamic_rules. */
#define VP_DYN_PLAYER_COUNT     (1u << 0) /* layout depends on player count */
#define VP_DYN_INGAME_CHANGES   (1u << 1) /* layout changes during gameplay */
#define VP_DYN_REORDER_POSSIBLE (1u << 2) /* viewports may exchange positions */

/*
 * A profile encodes verified (or explicitly theoretical) knowledge about a
 * specific game's split-screen layout. Automatic runtime detection remains the
 * default; profiles only add confidence, provide a reliable player->viewport
 * mapping, or (when force_layout is set AND verified) override detection via
 * an explicit compatibility rule.
 */
typedef struct {
   uint32_t  crc1, crc2;            /* Match keys; 0 acts as a wildcard. */
   char      md5[33];               /* Exact MD5 match; "" acts as a wildcard. */
   uint16_t  cartridge_id;          /* Exact cartridge-id match; 0 = wildcard. */
   vp_layout_t layout;              /* Expected layout. */
   uint8_t   viewport_count;        /* Expected (verified) view count. */
   vp_rect_t viewports[VP_MAX_VIEWPORTS]; /* Expected rects (output pixels, 0 = unspecified). */
   /* Reliable player->viewport mapping. Index = player (0-3), value = viewport
    * index (0 .. viewport_count-1). Use VP_PLAYER_UNKNOWN for players that are
    * not mapped. NOTE: 0 is a valid viewport index, so initialize unmapped
    * entries to VP_PLAYER_UNKNOWN explicitly (do not rely on zero-init). */
   uint8_t   player_to_viewport[4];
   bool      force_layout;          /* Explicit compatibility override of runtime detection. */
   char      note[96];              /* Evidence / validation notes. */

   /* --- validation-system fields (see status enum above) --- */
   uint8_t   status;                /* vp_profile_status_t; 0 = DETECTED. */
   uint16_t  profile_version;       /* bump on every profile revision. */
   uint8_t   player_count;          /* expected player count; 0 = any. */
   uint8_t   mode;                  /* 0 = any, 1 = 2-player, 2 = 4-player, 3 = other. */
   uint8_t   coord_space;           /* VP_COORD_* (space of viewports[]). */
   uint8_t   hud_behavior;          /* VP_HUD_* (how HUD is handled). */
   uint8_t   aspect_behavior;       /* VP_ASPECT_* (expected viewport aspect). */
   uint8_t   dynamic_rules;         /* VP_DYN_* bitmask. */
   uint8_t   version_match;         /* non-zero: require game version == version. */
   uint8_t   version;               /* expected ROM header version. */
   uint8_t   country_match;         /* non-zero: require game country == country. */
   uint8_t   country;               /* expected country/region code. */
} vp_profile_t;

/* True only for status == VP_PROFILE_VERIFIED (the sole isolatable status). */
static inline bool vp_profile_is_verified(const vp_profile_t *p)
{
   return p != NULL && p->status == (uint8_t)VP_PROFILE_VERIFIED;
}

/* Register a profile at runtime (e.g. from a user compatibility file). */
void vp_profile_register(const vp_profile_t *profile);

/* Find the profile matching the given game info, or NULL. */
const vp_profile_t *vp_profile_find(const vp_game_info_t *info);

/* The profile currently matched for the loaded game (set by
 * vp_set_game_info), or NULL. Used by the netplay viewport decision layer
 * to require a *verified* mapping before any per-player rendering. */
const vp_profile_t *vp_get_active_profile(void);

/* Number of registered profiles (for diagnostics / tests). */
unsigned vp_profile_count(void);

/* ------------------------------------------------------------------ */
/* Names / diagnostics                                                 */
/* ------------------------------------------------------------------ */

const char *vp_layout_name(vp_layout_t layout);   /* e.g. "HORIZONTAL_2P" */
const char *vp_layout_short(vp_layout_t layout);  /* e.g. "2P-H" */
const char *vp_status_name(vp_status_t status);   /* e.g. "CONFIRMED" */

/* Human-readable dump of the current result into buf (for logging / OSD). */
void vp_result_to_string(const vp_detection_result_t *r, char *buf, unsigned buf_size);

#ifdef __cplusplus
}
#endif

#endif /* VIEWPORT_H */
