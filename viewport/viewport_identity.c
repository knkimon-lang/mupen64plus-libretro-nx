/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64Plus-Next - viewport_identity.c                                 *
 *   Evidence-based player<->view identity correlation.                     *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include <string.h>
#include "viewport_identity.h"

/* ------------------------------------------------------------------ */
/* bounded state                                                        */
/* ------------------------------------------------------------------ */

typedef struct {
   bool      used;        /* entry occupied by a tracked view */
   vp_rect_t rect;        /* last matched rect (VI pixels) */
   uint32_t  cam_hash;    /* last known camera hash (0 = none seen) */
   uint32_t  cam_changes; /* cumulative camera changes (diagnostics) */
   uint32_t  last_seen;   /* frame index of last match */
   uint8_t   obs_index;   /* index within the most recent observed set */
   uint8_t   absent;      /* consecutive unmatched frames */
} vp_tracked_view_t;

typedef struct {
   uint32_t last_hash;                 /* last reported input hash */
   bool     have_hash;
   int      age;                       /* -1 = no window; 0..LAG-1 = watching */
   uint8_t  support[VP_IDENTITY_MAX_VIEWS]; /* unambiguous events per view slot */
} vp_slot_state_t;

static vp_tracked_view_t g_views[VP_IDENTITY_MAX_VIEWS];
static vp_slot_state_t   g_slots[VP_IDENTITY_MAX_SLOTS];
static uint32_t          g_frame;      /* frames observed (0 before first) */
static uint8_t           g_nviews;     /* used entries in g_views */

/* ------------------------------------------------------------------ */
/* helpers                                                              */
/* ------------------------------------------------------------------ */

static int32_t iabs32(int32_t v) { return v < 0 ? -v : v; }

/* Geometric continuity: same view across frames when centers are close
 * relative to size and sizes are comparable. Deliberately tolerant (a moving
 * HUD-adjacent viewport can shift slightly) but strict enough that distinct
 * split-screen quadrants never match each other. */
static bool rects_close(const vp_rect_t *a, const vp_rect_t *b)
{
   int32_t aw = a->width  < 0 ? -a->width  : a->width;
   int32_t ah = a->height < 0 ? -a->height : a->height;
   int32_t bw = b->width  < 0 ? -b->width  : b->width;
   int32_t bh = b->height < 0 ? -b->height : b->height;
   if (aw <= 0 || ah <= 0 || bw <= 0 || bh <= 0)
      return false;
   /* size comparability: neither dimension may differ by more than 2x */
   int32_t wmin = aw < bw ? aw : bw, wmax = aw < bw ? bw : aw;
   int32_t hmin = ah < bh ? ah : bh, hmax = ah < bh ? bh : ah;
   if (wmax > wmin * 2 || hmax > hmin * 2)
      return false;
   int32_t acx = a->x + aw / 2, acy = a->y + ah / 2;
   int32_t bcx = b->x + bw / 2, bcy = b->y + bh / 2;
   int32_t tol = (wmin < bw ? wmin : bw) / 4;
   int32_t tolh = (hmin < bh ? hmin : bh) / 4;
   if (tol < 4)  tol = 4;
   if (tolh < 4) tolh = 4;
   return iabs32(acx - bcx) <= tol && iabs32(acy - bcy) <= tolh;
}

static uint8_t popcount4(uint8_t m)
{
   uint8_t c = 0;
   while (m) { c += (uint8_t)(m & 1u); m >>= 1; }
   return c;
}

/* Invalidate ALL accumulated support: the layout changed, so any previous
 * correlation refers to views that no longer exist in this form (a stale
 * mapping can never survive into a different layout).
 *
 * In-flight correlation WINDOWS are deliberately preserved: they span at most
 * VP_IDENTITY_LAG_FRAMES and represent live causality ("player P just changed
 * input; watch for the camera response"). Killing them here would discard the
 * first input event of every freshly-established layout (the establishing
 * frame itself is a layout change), systematically under-crediting. Safety is
 * still preserved by the exactly-one-view-changed ambiguity guard and by the
 * CONFIRM threshold: a single coincidental credit can never create a
 * candidate. */
static void invalidate_all_evidence(void)
{
   for (int s = 0; s < VP_IDENTITY_MAX_SLOTS; ++s)
      memset(g_slots[s].support, 0, sizeof(g_slots[s].support));
}

static vp_tracked_view_t *alloc_view(uint32_t frame)
{
   /* prefer a free entry */
   for (int i = 0; i < VP_IDENTITY_MAX_VIEWS; ++i)
   {
      if (!g_views[i].used)
      {
         memset(&g_views[i], 0, sizeof(g_views[i]));
         g_views[i].used = true;
         g_views[i].last_seen = frame;
         g_nviews++;
         return &g_views[i];
      }
   }
   /* all occupied: evict the most absent (stalest) view */
   int worst = 0;
   for (int i = 1; i < VP_IDENTITY_MAX_VIEWS; ++i)
      if (g_views[i].absent > g_views[worst].absent)
         worst = i;
   memset(&g_views[worst], 0, sizeof(g_views[worst]));
   g_views[worst].used = true;
   g_views[worst].last_seen = frame;
   return &g_views[worst];
}

/* ------------------------------------------------------------------ */
/* lifecycle                                                            */
/* ------------------------------------------------------------------ */

void vp_identity_reset(void)
{
   memset(g_views, 0, sizeof(g_views));
   memset(g_slots, 0, sizeof(g_slots));
   for (int s = 0; s < VP_IDENTITY_MAX_SLOTS; ++s)
      g_slots[s].age = -1;
   g_frame = 0;
   g_nviews = 0;
}

uint8_t vp_identity_view_count(void)
{
   return g_nviews;
}

/* ------------------------------------------------------------------ */
/* per-frame observation + correlation                                  */
/* ------------------------------------------------------------------ */

void vp_identity_observe_views(const vp_rect_t *rects,
                               const uint32_t *cam_hashes,
                               uint8_t count)
{
   if (count > VP_IDENTITY_MAX_VIEWS)
      count = VP_IDENTITY_MAX_VIEWS;

   g_frame++;

   /* 1. Match observed rects to tracked views (geometric continuity). */
   bool layout_changed = false;
   uint8_t changed_mask = 0;              /* bit i: tracked view i changed camera */
   bool    claimed[VP_IDENTITY_MAX_VIEWS] = { false };

   for (uint8_t i = 0; i < count; ++i)
   {
      int best = -1;
      int32_t best_dist = 0x7FFFFFFF;
      for (int v = 0; v < VP_IDENTITY_MAX_VIEWS; ++v)
      {
         if (!g_views[v].used || claimed[v])
            continue;
         if (!rects_close(&rects[i], &g_views[v].rect))
            continue;
         int32_t acx = rects[i].x + rects[i].width / 2;
         int32_t acy = rects[i].y + rects[i].height / 2;
         int32_t bcx = g_views[v].rect.x + g_views[v].rect.width / 2;
         int32_t bcy = g_views[v].rect.y + g_views[v].rect.height / 2;
         int32_t d = iabs32(acx - bcx) + iabs32(acy - bcy);
         if (d < best_dist)
         {
            best_dist = d;
            best = v;
         }
      }

      vp_tracked_view_t *tv;
      if (best >= 0)
      {
         tv = &g_views[best];
         claimed[best] = true;
      }
      else
      {
         tv = alloc_view(g_frame);
         /* the freshly allocated entry WAS observed this frame: mark it
          * claimed so same-frame aging does not count it as absent. */
         claimed[(unsigned)(tv - g_views)] = true;
         layout_changed = true;   /* a genuinely new view appeared */
      }

      /* Camera evidence: a non-zero hash differing from the last known one
       * is a camera change for this view. */
      uint32_t h = (cam_hashes && i < count) ? cam_hashes[i] : 0u;
      if (h != 0u && h != tv->cam_hash)
      {
         tv->cam_hash = h;
         tv->cam_changes++;
         changed_mask |= (uint8_t)(1u << (tv - g_views));
      }

      tv->rect = rects[i];
      tv->last_seen = g_frame;
      tv->obs_index = i;
      tv->absent = 0;
   }

   /* 2. Age out views that disappeared; removal is a layout change. */
   for (int v = 0; v < VP_IDENTITY_MAX_VIEWS; ++v)
   {
      if (!g_views[v].used || claimed[v])
         continue;
      g_views[v].absent++;
      if (g_views[v].absent >= 2)
      {
         g_views[v].used = false;
         g_nviews--;
         layout_changed = true;
      }
   }

   if (layout_changed)
      invalidate_all_evidence();

   /* 3. Correlate: input windows opened on previous/same frames look for an
       UNAMBIGUOUS single-view camera response. One input change can earn at
       most ONE support event (the window is consumed on credit), so support
       counts clean input->camera attribution events, not animation frames. */
   for (int s = 0; s < VP_IDENTITY_MAX_SLOTS; ++s)
   {
      if (g_slots[s].age < 0)
         continue;
      uint8_t n_changed = popcount4(changed_mask);
      if (n_changed == 1)
      {
         /* exactly one view's camera changed: unambiguous attribution */
         for (int v = 0; v < VP_IDENTITY_MAX_VIEWS; ++v)
         {
            if ((changed_mask & (uint8_t)(1u << v)) &&
                g_slots[s].support[v] < 250)
            {
               g_slots[s].support[v] = (uint8_t)(g_slots[s].support[v] + 1);
               break;
            }
         }
         g_slots[s].age = -1; /* window consumed */
      }
      else
      {
         /* 0 or >=2 changed views: ambiguous - no evidence (by design). */
         g_slots[s].age++;
         if (g_slots[s].age >= VP_IDENTITY_LAG_FRAMES)
            g_slots[s].age = -1;
      }
   }
}

void vp_identity_input_changed(int slot, uint32_t input_hash)
{
   if (slot < 0 || slot >= VP_IDENTITY_MAX_SLOTS)
      return;
   vp_slot_state_t *s = &g_slots[slot];
   if (s->have_hash && s->last_hash == input_hash)
      return; /* not actually a change */
   s->last_hash = input_hash;
   s->have_hash = true;
   s->age = 0; /* open the correlation window (this frame counts) */
}

/* ------------------------------------------------------------------ */
/* candidate query                                                      */
/* ------------------------------------------------------------------ */

bool vp_identity_get_mapping(int slot, vp_identity_mapping_t *out)
{
   if (!out)
      return false;
   memset(out, 0, sizeof(*out));
   out->player_slot = slot;
   out->verified = false; /* correlation NEVER verifies */

   if (slot < 0 || slot >= VP_IDENTITY_MAX_SLOTS)
      return false;

   const vp_slot_state_t *s = &g_slots[slot];

   /* best supported view */
   int best = -1;
   uint8_t best_sup = 0;
   uint8_t second = 0;
   for (int v = 0; v < VP_IDENTITY_MAX_VIEWS; ++v)
   {
      if (!g_views[v].used)
         continue;
      uint8_t sup = s->support[v];
      if (sup > best_sup)
      {
         second = best_sup;
         best_sup = sup;
         best = v;
      }
      else if (sup > second)
      {
         second = sup;
      }
   }

   if (best < 0 || best_sup < VP_IDENTITY_CONFIRM)
      return false; /* no stable candidate yet */
   if (second > VP_IDENTITY_CONFLICT_MAX)
      return false; /* competing evidence: not stable */

   const vp_tracked_view_t *tv = &g_views[best];
   if (tv->absent != 0)
      return false; /* the view is not currently present: mapping not usable */

   out->has_candidate = true;
   out->view_index = tv->obs_index;
   out->rect = tv->rect; /* latest tracked geometry (VI pixels) */
   out->events = (uint8_t)best_sup; /* clean attribution events (<=250) */
   uint32_t conf = 60u + (best_sup - (uint32_t)VP_IDENTITY_CONFIRM) * 8u;
   out->confidence = (uint8_t)(conf > 100u ? 100u : conf);
   return true;
}
