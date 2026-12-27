/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64Plus-Next - viewport_internal.h                                *
 *   Internal state of the split-screen / viewport detection subsystem.     *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#ifndef VIEWPORT_INTERNAL_H
#define VIEWPORT_INTERNAL_H

#include "viewport.h"

/* ------------------------------------------------------------------ */
/* Tunables                                                           */
/* ------------------------------------------------------------------ */

/* Minimum fraction of the output area a rectangle must cover to be
 * considered a gameplay viewport (filters HUDs, minimaps, status panels). */
#define VP_MIN_VIEWPORT_AREA_FRACTION   0.10f

/* Two rectangles whose centers are within this pixel distance (scaled by the
 * output diagonal) are treated as the same viewport (dedup). */
#define VP_DEDUP_CENTER_TOL_PX          6.0f

/* If the intersection-over-union of two rects exceeds this, they are treated
 * as the same viewport (a repeated / near-identical set) rather than two
 * independent viewports. Kept high so a half-screen viewport inside a
 * full-screen clear (IOU = 0.5) is NOT mistaken for a duplicate. */
#define VP_DEDUP_IOU                    0.85f

/* Number of frames kept in the temporal stability ring buffer. */
#define VP_STABILITY_WINDOW             90

/* Fraction of the last VP_STABILITY_WINDOW frames that must agree on the
 * same layout class for the layout to be considered temporally stable. */
#define VP_STABILITY_REQUIRED_FRACTION  0.60f

/* Minimum number of consecutive agreeing frames before stability counts. */
#define VP_STABILITY_MIN_FRAMES         12

/* Confidence thresholds. */
#define VP_CONF_CONFIRMED               0.75f
#define VP_CONF_PROVISIONAL             0.40f

/* Evidence weights used to build the confidence score. */
#define VP_W_SCISSOR_TILING             0.30f
#define VP_W_TEMPORAL_STABILITY         0.25f
#define VP_W_GRID_ALIGNED               0.15f
#define VP_W_MULTI_DL                   0.10f
#define VP_W_GSP_VIEWPORT               0.10f
#define VP_W_COLOR_IMAGE_SPLIT          0.05f
#define VP_W_PROJECTION_SPLIT           0.05f
#define VP_W_PROFILE_MATCH              0.15f

/* ------------------------------------------------------------------ */
/* Per-frame classification cache                                     */
/* ------------------------------------------------------------------ */

typedef struct {
   vp_layout_t layout;        /* Layout class detected for this frame. */
   uint8_t     viewport_count;
   uint8_t     valid;         /* 1 if the frame produced a usable classification. */
} vp_frame_record_t;

/* ------------------------------------------------------------------ */
/* Detector state (single global instance)                            */
/* ------------------------------------------------------------------ */

typedef struct {
   bool  enabled;
   bool  game_info_set;

   vp_game_info_t         game;
   vp_detection_result_t  result;

   /* Temporal stability tracking. */
   vp_frame_record_t history[VP_STABILITY_WINDOW];
   unsigned             history_head;   /* Next write index. */
   unsigned             history_count;  /* Number of valid entries (<= window). */

   /* Consecutive-frame run length of the current dominant layout. */
   vp_layout_t   run_layout;
   unsigned      run_length;

   /* Number of frames processed since the last reset. */
   uint64_t      frame_counter;

   /* Last seen split-screen viewport set, kept so menu / transition frames
    * of an otherwise stable split-screen game still report usable rects. */
   vp_rect_t     stable_viewports[VP_MAX_VIEWPORTS];
   uint8_t       stable_viewport_count;

   /* Cached profile match (recomputed only when game info changes). */
   const vp_profile_t *profile;

   /* Output (VI) dimensions of the most recent processed frame, in the same
    * pixel space as result.viewports[]. 0 = unknown. Used by the netplay
    * isolation bridge so a viewport rect and its VI dimensions are always
    * expressed in one consistent space. */
   uint32_t      out_width;
   uint32_t      out_height;
} vp_state_t;

extern vp_state_t g_vp_state;

/* ------------------------------------------------------------------ */
/* Internal helpers (viewport_id.c / viewport_profiles.c /             */
/* viewport_detect.c)                                                  */
/* ------------------------------------------------------------------ */

/* viewport_api.c */
void vp_ensure_init(void);                              /* lazy init guard */

/* viewport_id.c */
void vp_id_build(vp_game_info_t *info);                 /* derive flags + id */
const char *vp_id_country_name(uint8_t country_code);   /* "US", "JP", ... */

/* viewport_profiles.c */
void vp_profiles_init(void);
void vp_profiles_register(const vp_profile_t *profile);
const vp_profile_t *vp_profiles_find(const vp_game_info_t *info);
unsigned vp_profiles_count(void);

/* viewport_detect.c */
/* Validate + dedup raw rects into out[], returning the accepted count.
 * out_width/out_height are the output dimensions (0 => unknown). */
unsigned vp_detect_filter_rects(const vp_rect_t *in, unsigned in_count,
                                uint32_t out_width, uint32_t out_height,
                                vp_rect_t *out, unsigned out_cap);
/* Classify a set of validated rects into a layout, filling evidence bits. */
vp_layout_t vp_detect_classify(const vp_rect_t *rects, unsigned count,
                               uint32_t out_width, uint32_t out_height,
                               uint32_t *evidence);
/* Update temporal stability given the latest frame classification. Returns
 * the stable layout (or VP_LAYOUT_UNKNOWN if not stable) and sets *stable. */
vp_layout_t vp_detect_stability(vp_layout_t frame_layout, uint8_t frame_count,
                                bool *stable, unsigned *agree_fraction_pct);
/* Compute the confidence score from evidence + stability + profile. */
float vp_detect_confidence(uint32_t evidence, bool stable,
                           vp_layout_t layout, bool profile_match,
                           bool profile_verified);
/* Decide the operational status + isolation_safe flag. */
void vp_detect_finalize(vp_layout_t layout, uint8_t viewport_count,
                        float confidence, bool stable, bool profile_match,
                        bool profile_forced, vp_status_t *status,
                        bool *isolation_safe);
/* Populate player->viewport mapping for a confirmed layout. When
 * canonical_sort is true the rects are reordered top-to-bottom/left-to-right
 * first (runtime detection). When false the rects are used as-is (verified
 * profile layout, whose viewports[] order is authoritative). */
void vp_detect_map_players(vp_layout_t layout, vp_rect_t *rects,
                           unsigned count, uint8_t *player_to_viewport,
                           const vp_profile_t *profile, bool canonical_sort);

#endif /* VIEWPORT_INTERNAL_H */
