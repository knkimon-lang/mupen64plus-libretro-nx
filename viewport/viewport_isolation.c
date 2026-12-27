/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64Plus-Next - viewport_isolation.c                                *
 *   Per-player renderer view isolation: target state + pure geometry.      *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include "viewport_isolation.h"
#include <string.h>

/* --- target state (bridge) ------------------------------------------------ */

/* Plain struct, no locks: written by the netplay glue and read by the
 * GLideN64 presentation hook. Netplay requires the Threaded Renderer to be
 * disabled, so both run on the emulation thread (see header threading note).
 * Dormant (active=false) until a VERIFIED profile passes every gate. */
static vp_isolation_target_t g_target;

/* Highest generation accepted by vpi_publish(); 0 after a clear. A publish
 * with generation <= this value is stale and rejected (§4). */
static uint32_t g_last_generation;

void vpi_set_target(const vp_isolation_target_t *target)
{
   if (!target || !target->active)
   {
      vpi_clear();
      return;
   }
   g_target = *target;
   g_target.active = true;
   g_last_generation = target->generation;
}

bool vpi_publish(const vp_isolation_target_t *t)
{
   if (!t || !t->active)
      return false;
   /* Stale-target rejection: the publisher's generation must advance. */
   if (t->generation == 0u || t->generation <= g_last_generation)
      return false;
   /* A target without valid identity/dimensions can never be applied. */
   if (t->vi_width == 0u || t->vi_height == 0u)
      return false;
   if (t->width <= 0 || t->height <= 0)
      return false;
   g_target = *t;
   g_target.active = true;
   g_last_generation = t->generation;
   return true;
}

void vpi_clear(void)
{
   memset(&g_target, 0, sizeof(g_target));
   g_target.active = false;
   g_last_generation = 0u;
}

bool vpi_get_target(vp_isolation_target_t *out)
{
   if (!out)
      return false;
   *out = g_target;
   return g_target.active;
}

vpi_alignment_reason_t vpi_check_alignment(const vp_isolation_target_t *t,
                                           bool interlaced,
                                           int32_t xoff_left,
                                           int32_t xoff_right,
                                           int32_t src_width,
                                           int32_t scanout_vi_width)
{
   if (!t || !t->active)
      return VPI_ALIGN_INACTIVE;
   if (t->generation == 0u || t->vi_width == 0u || t->vi_height == 0u ||
       t->width <= 0 || t->height <= 0)
      return VPI_ALIGN_STALE;
   if (interlaced)
      return VPI_ALIGN_INTERLACED;
   if (xoff_left != 0 || xoff_right != 0)
      return VPI_ALIGN_ORIGIN_OFFSET;
   if (scanout_vi_width <= 0)
      return VPI_ALIGN_SPACE_MISMATCH;
   if (src_width != scanout_vi_width)
      return VPI_ALIGN_PARTIAL_SCANOUT;
   if ((int32_t)t->vi_width != scanout_vi_width)
      return VPI_ALIGN_SPACE_MISMATCH;
   return VPI_ALIGN_OK;
}

/* --- pure geometry --------------------------------------------------------- */

/* Round-to-nearest for a finite double, then clamp to [lo,hi]. */
static int32_t rclamp(double v, int32_t lo, int32_t hi)
{
   double r = (v >= 0.0) ? (double)(int32_t)(v + 0.5)
                         : -(double)(int32_t)((-v) + 0.5);
   if (r < (double)lo) r = (double)lo;
   if (r > (double)hi) r = (double)hi;
   return (int32_t)r;
}

/* Clamp a fraction to [0,1]. */
static double dclamp01(double v)
{
   if (v < 0.0)
      return 0.0;
   if (v > 1.0)
      return 1.0;
   return v;
}

void vpi_map_viewport(const int32_t in_src[4], const int32_t in_dst[4],
                      int32_t vp_x, int32_t vp_y, int32_t vp_w, int32_t vp_h,
                      int32_t vi_w, int32_t vi_h,
                      int32_t out_src[4], int32_t out_dst[4])
{
   /* Degenerate inputs => fall back to the normal full-screen coordinates so
    * a bad/empty target can never produce a garbage blit. */
   if (!in_src || !in_dst || !out_src || !out_dst ||
       vi_w <= 0 || vi_h <= 0 || vp_w <= 0 || vp_h <= 0 ||
       in_src[2] <= in_src[0] || in_src[3] <= in_src[1] ||
       in_dst[2] <= in_dst[0] || in_dst[3] <= in_dst[1])
   {
      if (out_src)
      {
         out_src[0] = in_src ? in_src[0] : 0;
         out_src[1] = in_src ? in_src[1] : 0;
         out_src[2] = in_src ? in_src[2] : 0;
         out_src[3] = in_src ? in_src[3] : 0;
      }
      if (out_dst)
      {
         out_dst[0] = in_dst ? in_dst[0] : 0;
         out_dst[1] = in_dst ? in_dst[1] : 0;
         out_dst[2] = in_dst ? in_dst[2] : 0;
         out_dst[3] = in_dst ? in_dst[3] : 0;
      }
      return;
   }

   const double srcW = (double)(in_src[2] - in_src[0]);
   const double srcH = (double)(in_src[3] - in_src[1]);
   const double dstW = (double)(in_dst[2] - in_dst[0]);
   const double dstH = (double)(in_dst[3] - in_dst[1]);

   /* Viewport position as a fraction of the VI output, clamped to [0,1]. */
   double fx0 = dclamp01((double)vp_x / (double)vi_w);
   double fx1 = dclamp01((double)(vp_x + vp_w) / (double)vi_w);
   double fy0 = dclamp01((double)vp_y / (double)vi_h);
   double fy1 = dclamp01((double)(vp_y + vp_h) / (double)vi_h);
   if (fx1 <= fx0 || fy1 <= fy0)
   {
      /* Viewport entirely outside the VI: nothing sensible to isolate. */
      out_src[0] = in_src[0];
      out_src[1] = in_src[1];
      out_src[2] = in_src[2];
      out_src[3] = in_src[3];
      out_dst[0] = in_dst[0];
      out_dst[1] = in_dst[1];
      out_dst[2] = in_dst[2];
      out_dst[3] = in_dst[3];
      return;
   }

   /* --- source crop (framebuffer texture pixels) --------------------------- */
   int32_t sx0 = rclamp((double)in_src[0] + fx0 * srcW, in_src[0], in_src[2]);
   int32_t sx1 = rclamp((double)in_src[0] + fx1 * srcW, in_src[0], in_src[2]);
   int32_t sy0 = rclamp((double)in_src[1] + fy0 * srcH, in_src[1], in_src[3]);
   int32_t sy1 = rclamp((double)in_src[1] + fy1 * srcH, in_src[1], in_src[3]);
   if (sx1 <= sx0) sx1 = sx0 + 1;
   if (sy1 <= sy0) sy1 = sy0 + 1;
   if (sx1 > in_src[2]) { sx0 = in_src[2] - 1; sx1 = in_src[2]; }
   if (sy1 > in_src[3]) { sy0 = in_src[3] - 1; sy1 = in_src[3]; }
   if (sx0 < in_src[0]) sx0 = in_src[0];
   if (sy0 < in_src[1]) sy0 = in_src[1];
   out_src[0] = sx0; out_src[1] = sy0; out_src[2] = sx1; out_src[3] = sy1;

   /* --- destination letterbox (window pixels) ------------------------------
    * The viewport occupies (fx1-fx0)*dstW by (fy1-fy0)*dstH on screen within
    * in_dst. Preserve THAT on-screen aspect and fit it into in_dst, centered,
    * adding black bars - never stretch. */
   const double vpOnW = (fx1 - fx0) * dstW;
   const double vpOnH = (fy1 - fy0) * dstH;
   double aspect = (vpOnH > 0.0) ? (vpOnW / vpOnH) : (dstW / dstH);
   if (!(aspect > 0.0)) aspect = dstW / dstH; /* NaN/0 guard */

   double outW, outH;
   const double screenAspect = (dstH > 0.0) ? (dstW / dstH) : 1.0;
   if (aspect >= screenAspect)
   {
      outW = dstW;            /* width-limited: pillarbox top/bottom */
      outH = dstW / aspect;
      if (outH > dstH) outH = dstH;
   }
   else
   {
      outH = dstH;            /* height-limited: letterbox left/right */
      outW = dstH * aspect;
      if (outW > dstW) outW = dstW;
   }
   if (outW < 1.0) outW = 1.0;
   if (outH < 1.0) outH = 1.0;

   const double cx = (double)(in_dst[0] + in_dst[2]) * 0.5;
   const double cy = (double)(in_dst[1] + in_dst[3]) * 0.5;
   int32_t dx0 = rclamp(cx - outW * 0.5, in_dst[0], in_dst[2]);
   int32_t dx1 = rclamp(cx + outW * 0.5, in_dst[0], in_dst[2]);
   int32_t dy0 = rclamp(cy - outH * 0.5, in_dst[1], in_dst[3]);
   int32_t dy1 = rclamp(cy + outH * 0.5, in_dst[1], in_dst[3]);
   if (dx1 <= dx0) dx1 = dx0 + 1;
   if (dy1 <= dy0) dy1 = dy0 + 1;
   if (dx1 > in_dst[2]) { dx0 = in_dst[2] - 1; dx1 = in_dst[2]; }
   if (dy1 > in_dst[3]) { dy0 = in_dst[3] - 1; dy1 = in_dst[3]; }
   if (dx0 < in_dst[0]) dx0 = in_dst[0];
   if (dy0 < in_dst[1]) dy0 = in_dst[1];
   out_dst[0] = dx0; out_dst[1] = dy0; out_dst[2] = dx1; out_dst[3] = dy1;
}
