/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64Plus-Next - viewport_detect.c                                 *
 *   Split-screen / viewport detection core logic.                        *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include <string.h>
#include "viewport_internal.h"

vp_state_t g_vp_state;

/* ------------------------------------------------------------------ */
/* Geometry helpers                                                    */
/* ------------------------------------------------------------------ */

static int32_t rect_area(const vp_rect_t *r)
{
   if (r->width <= 0 || r->height <= 0)
      return 0;
   return r->width * r->height;
}

static int32_t rect_intersection_area(const vp_rect_t *a, const vp_rect_t *b)
{
   int32_t x0 = (a->x > b->x) ? a->x : b->x;
   int32_t y0 = (a->y > b->y) ? a->y : b->y;
   int32_t x1a = a->x + a->width,  y1a = a->y + a->height;
   int32_t x1b = b->x + b->width,  y1b = b->y + b->height;
   int32_t x1 = (x1a < x1b) ? x1a : x1b;
   int32_t y1 = (y1a < y1b) ? y1a : y1b;
   int32_t w = x1 - x0, h = y1 - y0;
   return (w > 0 && h > 0) ? (w * h) : 0;
}

/* Fraction of `a` that lies inside `b` (0..1). */
static float rect_containment(const vp_rect_t *a, const vp_rect_t *b)
{
   int32_t aa = rect_area(a);
   if (aa <= 0)
      return 0.0f;
   return (float)rect_intersection_area(a, b) / (float)aa;
}

static float rect_iou(const vp_rect_t *a, const vp_rect_t *b)
{
   int32_t inter = rect_intersection_area(a, b);
   if (inter <= 0)
      return 0.0f;
   int64_t union_area = (int64_t)rect_area(a) + (int64_t)rect_area(b) - inter;
   if (union_area <= 0)
      return 0.0f;
   return (float)inter / (float)union_area;
}

/* Horizontal overlap length of two rects' x-ranges. */
static int32_t x_overlap(const vp_rect_t *a, const vp_rect_t *b)
{
   int32_t x0 = (a->x > b->x) ? a->x : b->x;
   int32_t x1a = a->x + a->width, x1b = b->x + b->width;
   int32_t x1 = (x1a < x1b) ? x1a : x1b;
   return x1 - x0 > 0 ? x1 - x0 : 0;
}
static int32_t y_overlap(const vp_rect_t *a, const vp_rect_t *b)
{
   int32_t y0 = (a->y > b->y) ? a->y : b->y;
   int32_t y1a = a->y + a->height, y1b = b->y + b->height;
   int32_t y1 = (y1a < y1b) ? y1a : y1b;
   return y1 - y0 > 0 ? y1 - y0 : 0;
}

/* Tolerance for "near equal" comparisons, scaled to the output size. */
static int32_t tol_px(int32_t dimension)
{
   int32_t t = dimension / 20; /* 5% */
   return t < 4 ? 4 : t;
}

static bool near_eq(int32_t a, int32_t b, int32_t tol)
{
   int32_t d = a - b;
   return (d < 0 ? -d : d) <= tol;
}

/* ------------------------------------------------------------------ */
/* Rect filtering / dedup                                              */
/* ------------------------------------------------------------------ */

/*
 * Validate and deduplicate candidate rectangles.
 *
 * Steps:
 *  1. Drop degenerate / tiny rects.
 *  2. Drop rects below the minimum area fraction (HUDs, minimaps, panels)
 *     when the output size is known; otherwise drop very small absolute rects.
 *  3. Drop near-duplicate rects (same viewport set repeatedly per frame).
 *  4. Drop "overlay" rects: a partial rect that is mostly contained inside a
 *     larger partial rect (status panels drawn over a viewport). Full-screen
 *     rects (>= 85% coverage) are NEVER used as containers, so a full-screen
 *     clear + split viewports is handled correctly (see vp_process_frame).
 */
unsigned vp_detect_filter_rects(const vp_rect_t *in, unsigned in_count,
                                uint32_t out_width, uint32_t out_height,
                                vp_rect_t *out, unsigned out_cap)
{
   unsigned accepted = 0;
   const float out_area_f = (out_width > 0 && out_height > 0)
                            ? (float)out_width * (float)out_height : 0.0f;
   const int32_t tol = tol_px(out_width > 0 ? (int32_t)out_width : 320);

   for (unsigned i = 0; i < in_count && accepted < out_cap; ++i)
   {
      const vp_rect_t *r = &in[i];
      if (r->width < 2 || r->height < 2)
         continue; /* degenerate */
      /* Sanity clamp: reject absurd dimensions that would overflow the area
       * computation or clearly are not real viewports. Real VI / framebuffer
       * dimensions never approach this bound. */
      if (r->width > 8192 || r->height > 8192)
         continue;

      int32_t area = rect_area(r);
      if (area <= 0)
         continue;

      /* Area-fraction filter. */
      if (out_area_f > 0.0f)
      {
         float frac = (float)area / out_area_f;
         if (frac < VP_MIN_VIEWPORT_AREA_FRACTION)
            continue;
      }
      else
      {
         /* Unknown output size: require a minimum absolute size. */
         if (area < 256)
            continue;
      }

      /* Dedup against already-accepted rects. */
      bool duplicate = false;
      for (unsigned j = 0; j < accepted; ++j)
      {
         const vp_rect_t *a = &out[j];
         /* Near-identical rect? */
         if (near_eq(r->x, a->x, tol) && near_eq(r->y, a->y, tol) &&
             near_eq(r->width, a->width, tol) && near_eq(r->height, a->height, tol))
         {
            duplicate = true;
            break;
         }
         /* High overlap (same viewport / mirror)? */
         if (rect_iou(r, a) >= VP_DEDUP_IOU)
         {
            duplicate = true;
            break;
         }
      }
      if (duplicate)
         continue;

      out[accepted++] = *r;
   }

   /* Overlay suppression among partial rects: drop a rect that is mostly
    * contained within a strictly larger partial rect. */
   if (accepted > 1 && out_area_f > 0.0f)
   {
      const float full_screen_frac = 0.85f;
      unsigned w = 0;
      for (unsigned i = 0; i < accepted; ++i)
      {
         const vp_rect_t *r = &out[i];
         float r_frac = (float)rect_area(r) / out_area_f;
         bool r_full = r_frac >= full_screen_frac;

         bool overlay = false;
         if (!r_full)
         {
            for (unsigned j = 0; j < accepted; ++j)
            {
               if (i == j)
                  continue;
               const vp_rect_t *o = &out[j];
               float o_frac = (float)rect_area(o) / out_area_f;
               bool o_full = o_frac >= full_screen_frac;
               if (o_full)
                  continue; /* never treat a full-screen clear as a container */
               if (rect_area(o) <= rect_area(r))
                  continue; /* container must be larger */
               /* r is mostly inside the larger partial rect o? */
               if (rect_containment(r, o) >= 0.70f &&
                   (float)rect_area(r) < 0.60f * (float)rect_area(o))
               {
                  overlay = true;
                  break;
               }
            }
         }
         if (!overlay)
            out[w++] = *r;
      }
      accepted = w;
   }

   return accepted;
}

/* ------------------------------------------------------------------ */
/* Classification                                                      */
/* ------------------------------------------------------------------ */

/* Cluster rect left-edges into bands; returns the number of distinct bands.
 * band_of[i] receives the band index for rect i. */
static unsigned cluster_bands(const vp_rect_t *rects, unsigned count,
                              bool horizontal, int32_t tol, unsigned *band_of)
{
   unsigned bands = 0;
   int32_t edges[VP_MAX_VIEWPORTS];
   for (unsigned i = 0; i < count; ++i)
   {
      int32_t e = horizontal ? rects[i].x : rects[i].y;
      int found = -1;
      for (unsigned b = 0; b < bands; ++b)
      {
         if (near_eq(e, edges[b], tol))
         {
            found = (int)b;
            break;
         }
      }
      if (found < 0 && bands < VP_MAX_VIEWPORTS)
      {
         edges[bands] = e;
         found = (int)bands;
         bands++;
      }
      band_of[i] = (found >= 0) ? (unsigned)found : 0;
   }
   return bands;
}

vp_layout_t vp_detect_classify(const vp_rect_t *rects, unsigned count,
                               uint32_t out_width, uint32_t out_height,
                               uint32_t *evidence)
{
   *evidence = 0;

   if (count == 0)
      return VP_LAYOUT_UNKNOWN;

   const float out_area_f = (out_width > 0 && out_height > 0)
                            ? (float)out_width * (float)out_height : 0.0f;
   const int32_t tol_x = tol_px(out_width > 0 ? (int32_t)out_width : 320);
   const int32_t tol_y = tol_px(out_height > 0 ? (int32_t)out_height : 240);

   if (count == 1)
   {
      const vp_rect_t *r = &rects[0];
      if (out_area_f > 0.0f)
      {
         float frac = (float)rect_area(r) / out_area_f;
         if (frac >= 0.85f)
            return VP_LAYOUT_NONE;      /* single full-screen viewport */
         return VP_LAYOUT_CUSTOM;       /* single large but partial rect */
      }
      /* Unknown output: assume a lone rect is the whole scene. */
      return VP_LAYOUT_NONE;
   }

   /* count >= 2: multiple large viewports => split-screen candidate. */
   *evidence |= VP_EV_SCISSOR_TILING;

   if (count == 2)
   {
      const vp_rect_t *a = &rects[0];
      const vp_rect_t *b = &rects[1];

      int32_t xo = x_overlap(a, b);
      int32_t yo = y_overlap(a, b);
      int32_t min_w = (a->width < b->width) ? a->width : b->width;
      int32_t min_h = (a->height < b->height) ? a->height : b->height;

      bool stacked   = (xo >= min_w / 2) && (yo == 0);          /* top/bottom */
      bool side_by_side = (yo >= min_h / 2) && (xo == 0);       /* left/right */

      /* Grid-aligned check: equal size along the split axis + aligned edges. */
      bool aligned = false;
      if (stacked)
         aligned = near_eq(a->width, b->width, tol_x) && near_eq(a->x, b->x, tol_x);
      else if (side_by_side)
         aligned = near_eq(a->height, b->height, tol_y) && near_eq(a->y, b->y, tol_y);

      if (aligned)
         *evidence |= VP_EV_GRID_ALIGNED;

      if (stacked)
         return VP_LAYOUT_HORIZONTAL_2P;
      if (side_by_side)
         return VP_LAYOUT_VERTICAL_2P;
      return VP_LAYOUT_CUSTOM; /* two large rects, neither cleanly stacked/side */
   }

   if (count == 3)
   {
      /* Three viewports: accept as THREE_PLAYER; alignment is informational. */
      unsigned band_x[VP_MAX_VIEWPORTS], band_y[VP_MAX_VIEWPORTS];
      unsigned bx = cluster_bands(rects, 3, true, tol_x, band_x);
      unsigned by = cluster_bands(rects, 3, false, tol_y, band_y);
      if (bx >= 2 && by >= 2)
         *evidence |= VP_EV_GRID_ALIGNED;
      return VP_LAYOUT_THREE_PLAYER;
   }

   /* count == 4: expect a 2x2 grid. */
   {
      unsigned band_x[VP_MAX_VIEWPORTS], band_y[VP_MAX_VIEWPORTS];
      unsigned bx = cluster_bands(rects, 4, true, tol_x, band_x);
      unsigned by = cluster_bands(rects, 4, false, tol_y, band_y);

      if (bx == 2 && by == 2)
      {
         /* Verify all four cells are occupied exactly once. */
         bool cell[2][2] = {{false,false},{false,false}};
         bool complete = true;
         for (unsigned i = 0; i < 4; ++i)
         {
            unsigned xi = band_x[i], yi = band_y[i];
            if (xi > 1 || yi > 1) { complete = false; break; }
            if (cell[yi][xi]) { complete = false; break; }
            cell[yi][xi] = true;
         }
         if (complete)
         {
            /* Equal cell sizes? */
            int32_t w0 = rects[0].width, h0 = rects[0].height;
            bool equal = true;
            for (unsigned i = 1; i < 4; ++i)
               if (!near_eq(rects[i].width, w0, tol_x) ||
                   !near_eq(rects[i].height, h0, tol_y))
               { equal = false; break; }
            if (equal)
               *evidence |= VP_EV_GRID_ALIGNED;
            return VP_LAYOUT_QUAD_4P;
         }
      }
      return VP_LAYOUT_CUSTOM; /* four rects, not a clean 2x2 grid */
   }
}

/* ------------------------------------------------------------------ */
/* Temporal stability                                                  */
/* ------------------------------------------------------------------ */

vp_layout_t vp_detect_stability(vp_layout_t frame_layout, uint8_t frame_count,
                                bool *stable, unsigned *agree_fraction_pct)
{
   vp_state_t *s = &g_vp_state;
   (void)frame_count;

   /* Record this frame. */
   unsigned idx = s->history_head;
   s->history[idx].layout = frame_layout;
   s->history[idx].viewport_count = frame_count;
   s->history[idx].valid = 1;
   s->history_head = (idx + 1) % VP_STABILITY_WINDOW;
   if (s->history_count < VP_STABILITY_WINDOW)
      s->history_count++;

   /* Trailing run length of the current frame layout. */
   unsigned run = 0;
   for (unsigned k = 1; k <= s->history_count; ++k)
   {
      unsigned h = (s->history_head + VP_STABILITY_WINDOW - k) % VP_STABILITY_WINDOW;
      if (s->history[h].valid && s->history[h].layout == frame_layout)
         run++;
      else
         break;
   }
   s->run_layout = frame_layout;
   s->run_length = run;

   /* Dominant layout over the window. */
   unsigned counts[8] = {0};
   for (unsigned k = 0; k < s->history_count; ++k)
   {
      unsigned h = (s->history_head + VP_STABILITY_WINDOW - 1 - k) % VP_STABILITY_WINDOW;
      if (s->history[h].valid && s->history[h].layout < 8)
         counts[s->history[h].layout]++;
   }
   vp_layout_t dominant = VP_LAYOUT_UNKNOWN;
   unsigned dominant_count = 0;
   for (int l = 0; l < 8; ++l)
   {
      if (counts[l] > dominant_count)
      {
         dominant_count = counts[l];
         dominant = (vp_layout_t)l;
      }
   }

   float frac = s->history_count > 0
                ? (float)dominant_count / (float)s->history_count : 0.0f;
   if (agree_fraction_pct)
      *agree_fraction_pct = (unsigned)(frac * 100.0f + 0.5f);

   if (s->history_count >= VP_STABILITY_MIN_FRAMES &&
       frac >= VP_STABILITY_REQUIRED_FRACTION)
   {
      *stable = true;
      return dominant;
   }
   *stable = false;
   return VP_LAYOUT_UNKNOWN;
}

/* Count how many distinct split-screen classes appear frequently in the
 * history window (used for DYNAMIC detection). */
static unsigned vp_detect_dynamic_split_classes(void)
{
   vp_state_t *s = &g_vp_state;
   if (s->history_count < VP_STABILITY_MIN_FRAMES)
      return 0;

   unsigned counts[8] = {0};
   for (unsigned k = 0; k < s->history_count; ++k)
   {
      unsigned h = (s->history_head + VP_STABILITY_WINDOW - 1 - k) % VP_STABILITY_WINDOW;
      if (s->history[h].valid && s->history[h].layout < 8)
         counts[s->history[h].layout]++;
   }
   float thresh = 0.15f * (float)s->history_count;
   unsigned split_classes = 0;
   static const vp_layout_t split_list[] = {
      VP_LAYOUT_HORIZONTAL_2P, VP_LAYOUT_VERTICAL_2P,
      VP_LAYOUT_QUAD_4P, VP_LAYOUT_THREE_PLAYER
   };
   for (unsigned i = 0; i < sizeof(split_list)/sizeof(split_list[0]); ++i)
      if ((float)counts[split_list[i]] >= thresh)
         split_classes++;
   return split_classes;
}

/* ------------------------------------------------------------------ */
/* Confidence & finalization                                           */
/* ------------------------------------------------------------------ */

float vp_detect_confidence(uint32_t evidence, bool stable,
                           vp_layout_t layout, bool profile_match,
                           bool profile_verified)
{
   (void)profile_verified;

   if (layout == VP_LAYOUT_UNKNOWN)
      return 0.10f;

   if (layout == VP_LAYOUT_NONE)
      return stable ? 0.85f : 0.30f;

   if (layout == VP_LAYOUT_DYNAMIC)
   {
      /* Dynamic layouts are inherently less certain. */
      float conf = 0.0f;
      if (evidence & VP_EV_SCISSOR_TILING)     conf += VP_W_SCISSOR_TILING;
      if (evidence & VP_EV_GSP_VIEWPORT)       conf += VP_W_GSP_VIEWPORT;
      if (evidence & VP_EV_PROJECTION_SPLIT)   conf += VP_W_PROJECTION_SPLIT;
      if (profile_match)                       conf += VP_W_PROFILE_MATCH;
      return conf > 1.0f ? 1.0f : conf;
   }

   float conf = 0.0f;
   if (evidence & VP_EV_SCISSOR_TILING)     conf += VP_W_SCISSOR_TILING;
   if (stable)                              conf += VP_W_TEMPORAL_STABILITY;
   if (evidence & VP_EV_GRID_ALIGNED)       conf += VP_W_GRID_ALIGNED;
   if (evidence & VP_EV_MULTI_DL)           conf += VP_W_MULTI_DL;
   if (evidence & VP_EV_GSP_VIEWPORT)       conf += VP_W_GSP_VIEWPORT;
   if (evidence & VP_EV_COLOR_IMAGE_SPLIT)  conf += VP_W_COLOR_IMAGE_SPLIT;
   if (evidence & VP_EV_PROJECTION_SPLIT)   conf += VP_W_PROJECTION_SPLIT;
   if (profile_match)                       conf += VP_W_PROFILE_MATCH;

   return conf > 1.0f ? 1.0f : conf;
}

void vp_detect_finalize(vp_layout_t layout, uint8_t viewport_count,
                        float confidence, bool stable, bool profile_match,
                        bool profile_forced, vp_status_t *status,
                        bool *isolation_safe)
{
   (void)profile_match;

   *isolation_safe = false;

   if (profile_forced)
   {
      /* An explicitly verified compatibility rule overrides detection. */
      *status = VP_STATUS_CONFIRMED;
      *isolation_safe = (layout != VP_LAYOUT_NONE &&
                         layout != VP_LAYOUT_UNKNOWN &&
                         layout != VP_LAYOUT_DYNAMIC &&
                         viewport_count >= 2);
      return;
   }

   switch (layout)
   {
      case VP_LAYOUT_NONE:
         *status = (stable && confidence >= 0.60f) ? VP_STATUS_CONFIRMED
                                                   : VP_STATUS_UNKNOWN;
         *isolation_safe = false;
         break;

      case VP_LAYOUT_UNKNOWN:
         *status = VP_STATUS_UNKNOWN;
         *isolation_safe = false;
         break;

      case VP_LAYOUT_DYNAMIC:
      case VP_LAYOUT_CUSTOM:
         /* Never auto-isolate non-standard or changing layouts. */
         *status = (confidence >= VP_CONF_PROVISIONAL) ? VP_STATUS_PROVISIONAL
                                                       : VP_STATUS_UNKNOWN;
         *isolation_safe = false;
         break;

      case VP_LAYOUT_HORIZONTAL_2P:
      case VP_LAYOUT_VERTICAL_2P:
      case VP_LAYOUT_QUAD_4P:
      case VP_LAYOUT_THREE_PLAYER:
      default:
         if (confidence >= VP_CONF_CONFIRMED && stable)
         {
            *status = VP_STATUS_CONFIRMED;
            *isolation_safe = (viewport_count >= 2);
         }
         else if (confidence >= VP_CONF_PROVISIONAL)
         {
            *status = VP_STATUS_PROVISIONAL;
            *isolation_safe = false;
         }
         else
         {
            *status = VP_STATUS_UNKNOWN;
            *isolation_safe = false;
         }
         break;
   }
}

/* ------------------------------------------------------------------ */
/* Player mapping                                                      */
/* ------------------------------------------------------------------ */

static void sort_rects_canonical(vp_rect_t *rects, unsigned count)
{
   /* Insertion sort by (y, x) - top-to-bottom, left-to-right. */
   for (unsigned i = 1; i < count; ++i)
   {
      vp_rect_t key = rects[i];
      unsigned j = i;
      while (j > 0 &&
             (rects[j-1].y > key.y ||
              (rects[j-1].y == key.y && rects[j-1].x > key.x)))
      {
         rects[j] = rects[j-1];
         j--;
      }
      rects[j] = key;
   }
}

void vp_detect_map_players(vp_layout_t layout, vp_rect_t *rects,
                           unsigned count, uint8_t *player_to_viewport,
                           const vp_profile_t *profile, bool canonical_sort)
{
   for (int i = 0; i < 4; ++i)
      player_to_viewport[i] = VP_PLAYER_UNKNOWN;

   if (count == 0)
      return;

   /* Canonical spatial ordering so indices are deterministic (runtime path).
    * Profile-forced layouts keep their authoritative viewports[] order. */
   if (canonical_sort)
      sort_rects_canonical(rects, count);

   /* Spatial default mapping (strong conventions for 2P; heuristic otherwise). */
   switch (layout)
   {
      case VP_LAYOUT_HORIZONTAL_2P:
         /* Sorted top-to-bottom: P1 = top, P2 = bottom. */
         if (count >= 2) { player_to_viewport[0] = 0; player_to_viewport[1] = 1; }
         break;
      case VP_LAYOUT_VERTICAL_2P:
         if (canonical_sort)
         {
            /* For side-by-side, ensure left-to-right order so P1 = left. */
            for (unsigned i = 1; i < count; ++i)
            {
               vp_rect_t key = rects[i];
               unsigned j = i;
               while (j > 0 && rects[j-1].x > key.x) { rects[j] = rects[j-1]; j--; }
               rects[j] = key;
            }
         }
         if (count >= 2) { player_to_viewport[0] = 0; player_to_viewport[1] = 1; }
         break;
      case VP_LAYOUT_QUAD_4P:
         /* Sorted (y,x): TL=P1, TR=P2, BL=P3, BR=P4. */
         if (count >= 4)
         {
            player_to_viewport[0] = 0; player_to_viewport[1] = 1;
            player_to_viewport[2] = 2; player_to_viewport[3] = 3;
         }
         break;
      case VP_LAYOUT_THREE_PLAYER:
         if (count >= 3)
         {
            player_to_viewport[0] = 0; player_to_viewport[1] = 1;
            player_to_viewport[2] = 2;
         }
         break;
      default:
         break;
   }

   /* A verified profile mapping takes precedence where it provides data.
    * For profile-forced layouts the mapping is authoritative and used as-is. */
   if (vp_profile_is_verified(profile))
   {
      for (int i = 0; i < 4; ++i)
      {
         uint8_t pv = profile->player_to_viewport[i];
         if (pv != VP_PLAYER_UNKNOWN && pv < count)
            player_to_viewport[i] = pv;
      }
   }
}

/* ------------------------------------------------------------------ */
/* Per-frame orchestration                                             */
/* ------------------------------------------------------------------ */

void vp_process_frame(const vp_frame_input_t *in)
{
   vp_state_t *s = &g_vp_state;
   vp_detection_result_t *res = &s->result;

   vp_ensure_init();
   if (!s->enabled || in == NULL)
      return;

   s->frame_counter++;

   /* Remember the output (VI) dimensions so the isolation bridge can express
    * a viewport rect and its VI space consistently (0 => unknown). Only
    * persist dimensions the caller vouches as genuine VI space; native-space
    * fallbacks on degenerate frames must never leak into VI references. */
   if (in->dims_are_vi_space && in->out_width > 0 && in->out_height > 0)
   {
      s->out_width = in->out_width;
      s->out_height = in->out_height;
   }

   /* 1. Validate + dedup candidate rects reported by the video plugin. */
   vp_rect_t rects[VP_MAX_INPUT_RECTS];
   unsigned n_rects = vp_detect_filter_rects(in->rects, in->rect_count,
                                             in->out_width, in->out_height,
                                             rects, VP_MAX_INPUT_RECTS);

   /* 2. Separate real viewport candidates from full-screen background/clear
    *    rects. A full-screen clear (>= 85% coverage) is not a player viewport;
    *    counting it would create false THREE_PLAYER / CUSTOM results. */
   const float out_area_f = (in->out_width > 0 && in->out_height > 0)
                            ? (float)in->out_width * (float)in->out_height : 0.0f;
   vp_rect_t partials[VP_MAX_INPUT_RECTS];
   unsigned n_partials = 0;
   unsigned n_fullscreen = 0;

   for (unsigned i = 0; i < n_rects; ++i)
   {
      bool is_full = (out_area_f > 0.0f) &&
                     ((float)rect_area(&rects[i]) / out_area_f >= 0.85f);
      if (is_full)
         n_fullscreen++;
      else if (n_partials < VP_MAX_INPUT_RECTS)
         partials[n_partials++] = rects[i];
   }

   /* If more partial rects than viewports were reported (e.g. a large HUD that
    * was not suppressed as an overlay), keep the largest ones: gameplay
    * viewports dominate the screen area. */
   vp_rect_t viewports[VP_MAX_VIEWPORTS];
   unsigned n_viewports = 0;
   if (n_partials <= VP_MAX_VIEWPORTS)
   {
      for (unsigned i = 0; i < n_partials; ++i)
         viewports[i] = partials[i];
      n_viewports = n_partials;
   }
   else
   {
      bool used[VP_MAX_INPUT_RECTS];
      for (unsigned i = 0; i < VP_MAX_INPUT_RECTS; ++i)
         used[i] = false;
      for (unsigned k = 0; k < VP_MAX_VIEWPORTS; ++k)
      {
         unsigned best = VP_MAX_INPUT_RECTS;
         int64_t best_area = -1;
         for (unsigned i = 0; i < n_partials; ++i)
         {
            if (used[i])
               continue;
            int64_t a = (int64_t)partials[i].width * (int64_t)partials[i].height;
            if (a > best_area)
            {
               best_area = a;
               best = i;
            }
         }
         if (best < VP_MAX_INPUT_RECTS)
         {
            used[best] = true;
            viewports[k] = partials[best];
         }
      }
      n_viewports = VP_MAX_VIEWPORTS;
   }

   /* 3. Classify this frame from the viewport candidates only. */
   uint32_t evidence = 0;
   vp_layout_t frame_layout;
   unsigned count = n_viewports; /* viewport count used by downstream steps */

   if (n_viewports >= 2)
   {
      frame_layout = vp_detect_classify(viewports, n_viewports,
                                        in->out_width, in->out_height,
                                        &evidence);
   }
   else if (n_viewports == 1)
   {
      /* A single partial rect (with or without a full-screen clear) is one
       * scene plus a HUD/overlay - not a split-screen layout. */
      frame_layout = VP_LAYOUT_NONE;
   }
   else
   {
      /* No partial viewports: a full-screen rect means a single viewport. */
      frame_layout = (n_fullscreen >= 1) ? VP_LAYOUT_NONE : VP_LAYOUT_UNKNOWN;
      if (n_fullscreen >= 1)
      {
         /* Represent the single full-screen viewport in the result. */
         for (unsigned i = 0; i < n_rects && n_viewports < VP_MAX_VIEWPORTS; ++i)
         {
            if (out_area_f > 0.0f &&
                ((float)rect_area(&rects[i]) / out_area_f >= 0.85f))
               viewports[n_viewports++] = rects[i];
         }
         count = n_viewports;
      }
   }

   /* 4. Corroborating signals supplied by the video plugin. */
   if (in->dlist_count >= 2 && count >= 2 && in->dlist_count >= (uint32_t)count)
      evidence |= VP_EV_MULTI_DL;
   if (in->gsp_viewport_set)
      evidence |= VP_EV_GSP_VIEWPORT;
   if (in->color_image_count >= 2)
      evidence |= VP_EV_COLOR_IMAGE_SPLIT;
   if (in->projection_count >= 2)
      evidence |= VP_EV_PROJECTION_SPLIT;

   /* 5. Temporal stability over the recent frame window. */
   bool stable = false;
   unsigned agree_pct = 0;
   vp_layout_t stable_layout = vp_detect_stability(frame_layout,
                                                   (uint8_t)count,
                                                   &stable, &agree_pct);
   (void)agree_pct;

   /* 6. Dynamic-layout detection: several split classes appearing often.
    *    This is checked independently of the `stable` flag, because a truly
    *    dynamic game (e.g. alternating 2P/4P) never has a single dominant
    *    layout and therefore would never be marked stable. */
   vp_layout_t final_layout = frame_layout;
   if (vp_detect_dynamic_split_classes() >= 2)
   {
      final_layout = VP_LAYOUT_DYNAMIC;
      stable = false; /* dynamic by definition: no single stable layout */
   }
   else if (stable)
   {
      final_layout = stable_layout;
   }

   /* 7. Profile lookup / explicit compatibility override. */
   const vp_profile_t *profile = s->profile;
   bool profile_match = (profile != NULL);
   bool profile_forced = false;
   if (profile_match && profile->force_layout && vp_profile_is_verified(profile))
   {
      final_layout = profile->layout;
      count = profile->viewport_count;
      for (unsigned i = 0; i < count && i < VP_MAX_VIEWPORTS; ++i)
         viewports[i] = profile->viewports[i];
      profile_forced = true;
      evidence |= VP_EV_PROFILE_FORCED;
   }
   else if (profile_match)
   {
      evidence |= VP_EV_PROFILE_MATCH;
   }

   /* 8. Confidence + operational status. */
   if (stable)
      evidence |= VP_EV_TEMPORAL_STABILITY;

   float confidence = vp_detect_confidence(evidence, stable, final_layout,
                                           profile_match,
                                           vp_profile_is_verified(profile));
   vp_status_t status;
   bool isolation_safe;
   vp_detect_finalize(final_layout, (uint8_t)count, confidence, stable,
                      profile_match, profile_forced, &status, &isolation_safe);

   /* 9. Decide which viewport rectangles to report.
    *
    *    For a split-screen layout we prefer the current frame's detected
    *    rects. If this particular frame is a menu / loading / transition
    *    without viewports (but the game is otherwise a stable split-screen
    *    title), we keep the last stable viewport set so consumers never see
    *    an empty list while the layout is CONFIRMED. */
   bool want_split =
      (final_layout == VP_LAYOUT_HORIZONTAL_2P) ||
      (final_layout == VP_LAYOUT_VERTICAL_2P)   ||
      (final_layout == VP_LAYOUT_QUAD_4P)       ||
      (final_layout == VP_LAYOUT_THREE_PLAYER);

   unsigned rep_count;
   vp_rect_t rep[VP_MAX_VIEWPORTS];

   if (want_split && count >= 1)
   {
      rep_count = (count < VP_MAX_VIEWPORTS) ? count : VP_MAX_VIEWPORTS;
      for (unsigned i = 0; i < rep_count; ++i)
         rep[i] = viewports[i];
      /* Remember as the stable reference for future menu frames. */
      s->stable_viewport_count = (uint8_t)rep_count;
      for (unsigned i = 0; i < rep_count; ++i)
         s->stable_viewports[i] = rep[i];
   }
   else if (want_split && s->stable_viewport_count >= 1)
   {
      rep_count = s->stable_viewport_count;
      if (rep_count > VP_MAX_VIEWPORTS) rep_count = VP_MAX_VIEWPORTS;
      for (unsigned i = 0; i < rep_count; ++i)
         rep[i] = s->stable_viewports[i];
   }
   else
   {
      rep_count = (count < VP_MAX_VIEWPORTS) ? count : VP_MAX_VIEWPORTS;
      for (unsigned i = 0; i < rep_count; ++i)
         rep[i] = viewports[i];
   }

   /* 10. Update the result snapshot. */
   res->layout = final_layout;
   res->status = status;
   res->viewport_count = (uint8_t)rep_count;
   res->confidence = confidence;
   res->evidence = evidence;
   res->last_update_frame = in->frame;
   res->frame_counter = s->frame_counter;
   res->isolation_safe = isolation_safe;

   memset(res->viewports, 0, sizeof(res->viewports));
   for (unsigned i = 0; i < rep_count && i < VP_MAX_VIEWPORTS; ++i)
      res->viewports[i] = rep[i];

   /* Player mapping. Profile-forced layouts keep their authoritative order
    * (no canonical re-sort); runtime detection uses canonical ordering. */
   vp_detect_map_players(final_layout, res->viewports, rep_count,
                         res->player_to_viewport,
                         profile_match ? profile : NULL,
                         !profile_forced);

   /* Keep a local copy of the game identity for the result snapshot. */
   res->game = s->game;
}
