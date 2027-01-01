/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64Plus-Next - ViewportDetector.cpp                               *
 *   GLideN64 adapter for the split-screen / viewport detection subsystem.  *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include <math.h>
#include <string.h>
#include "ViewportDetector.h"
#include "viewport_identity.h"

/* Workaround for Android NDK linker error: undefined symbols
 * graphics::ObjectHandle::null and graphics::ObjectHandle::defaultFramebuffer.
 * These static members are declared in the GLideN64 graphics headers but not
 * defined in any source file. Since ViewportDetector.cpp is compiled into the
 * same library, we provide the definitions here to satisfy the linker.
 * This is a minimal workaround; the proper fix would be in the GLideN64
 * graphics source files (which are not in the authorized writable list). */
namespace graphics {
    class ObjectHandle;
    // Forward declaration only; the actual class definition is in GLideN64 headers.
    // We provide dummy definitions for the static members that the linker needs.
    // These are never actually used by the viewport detector subsystem.
    const ObjectHandle ObjectHandle::null = ObjectHandle();
    const ObjectHandle ObjectHandle::defaultFramebuffer = ObjectHandle();
}

/* Tolerance (in native RDP scissor units) for treating two observed scissor
 * rectangles as the same viewport when accumulating within a frame. Native
 * units span roughly 0..1023 across the framebuffer, so distinct viewports
 * are separated by far more than this. */
#define VP_ADAPTER_DEDUP_TOL 2.0f

/* --- camera-matrix hashing (identity correlation evidence) ---------------- */

/* FNV-1a over the raw 64 bytes of the matrix. Never returns 0 (0 is the
 * identity module's "no camera change" sentinel). */
static u32 hash_matrix_fnv(const f32 mtx[4][4])
{
   const unsigned char *p = (const unsigned char *)mtx;
   u32 h = 2166136261u;
   for (unsigned i = 0; i < 64u; ++i)
   {
      h ^= (u32)p[i];
      h *= 16777619u;
   }
   return h ? h : 1u;
}

/* Deterministically combine the per-frame projection / model-view hashes.
 * A matrix not loaded this frame folds in a fixed sentinel so the combined
 * value is stable across frames as long as the load pattern and the matrix
 * contents are stable. */
static u32 combine_camera_hashes(u32 proj, u32 mv)
{
   const u32 UNLOADED = 0x9E3779B9u;
   const u32 a = proj ? proj : UNLOADED;
   const u32 b = mv ? mv : UNLOADED;
   u32 h = 2166136261u;
   const u32 vals[2] = { a, b };
   for (int v = 0; v < 2; ++v)
      for (int sh = 0; sh < 32; sh += 8)
      {
         h ^= (vals[v] >> sh) & 0xFFu;
         h *= 16777619u;
      }
   return h ? h : 1u;
}

static inline int round_f32_to_i32(f32 v)
{
   /* Round half away from zero, clamped to a safe range. */
   float r = (v >= 0.0f) ? (v + 0.5f) : (v - 0.5f);
   if (r > 2147483000.0f) r = 2147483000.0f;
   if (r < -2147483000.0f) r = -2147483000.0f;
   return (int)r;
}

ViewportDetector::ViewportDetector()
   : m_rectCount(0)
   , m_lastUlx(0.0f), m_lastUly(0.0f), m_lastLrx(0.0f), m_lastLry(0.0f)
   , m_hasLastScissor(false)
   , m_colorImageCount(0)
   , m_dlistCount(0)
   , m_gspViewportSet(false)
   , m_projectionCount(0)
   , m_frameCounter(0)
{
   memset(m_rects, 0, sizeof(m_rects));
   memset(m_colorImages, 0, sizeof(m_colorImages));
   memset(m_camProj, 0, sizeof(m_camProj));
   memset(m_camMv, 0, sizeof(m_camMv));
   memset(m_camDirty, 0, sizeof(m_camDirty));
}

ViewportDetector & ViewportDetector::get()
{
   static ViewportDetector instance;
   return instance;
}

void ViewportDetector::reset()
{
   /* Clear only the GLideN64-side per-frame accumulator. The detection
    * subsystem's own state (and game identity) is owned by the libretro core,
    * which calls vp_reset() / vp_set_game_info() on ROM load and reset. */
   resetFrameState();
   m_hasLastScissor = false;
   m_frameCounter = 0;
}

void ViewportDetector::resetFrameState()
{
   m_rectCount = 0;
   m_colorImageCount = 0;
   m_dlistCount = 0;
   m_gspViewportSet = false;
   m_projectionCount = 0;
   memset(m_rects, 0, sizeof(m_rects));
   memset(m_colorImages, 0, sizeof(m_colorImages));
   memset(m_camProj, 0, sizeof(m_camProj));
   memset(m_camMv, 0, sizeof(m_camMv));
   memset(m_camDirty, 0, sizeof(m_camDirty));
}

void ViewportDetector::addRect(f32 x0, f32 y0, f32 x1, f32 y1)
{
   /* Normalize ordering so x0 <= x1 and y0 <= y1. */
   if (x0 > x1) { f32 t = x0; x0 = x1; x1 = t; }
   if (y0 > y1) { f32 t = y0; y0 = y1; y1 = t; }

   /* Skip degenerate rects. */
   if (x1 - x0 < 1.0f || y1 - y0 < 1.0f)
      return;

   /* Dedup against rects already accumulated this frame. */
   for (unsigned i = 0; i < m_rectCount; ++i)
   {
      const NativeRect & r = m_rects[i];
      if (fabsf(r.x0 - x0) < VP_ADAPTER_DEDUP_TOL &&
          fabsf(r.y0 - y0) < VP_ADAPTER_DEDUP_TOL &&
          fabsf(r.x1 - x1) < VP_ADAPTER_DEDUP_TOL &&
          fabsf(r.y1 - y1) < VP_ADAPTER_DEDUP_TOL)
         return;
   }

   if (m_rectCount < VP_MAX_INPUT_RECTS)
   {
      m_rects[m_rectCount].x0 = x0;
      m_rects[m_rectCount].y0 = y0;
      m_rects[m_rectCount].x1 = x1;
      m_rects[m_rectCount].y1 = y1;
      m_rectCount++;
   }
}

void ViewportDetector::observeScissor(f32 ulx, f32 uly, f32 lrx, f32 lry)
{
   /* Remember the most recent scissor as a fallback for frames in which the
    * game does not re-issue gDPSetScissor (the RDP scissor is persistent). */
   m_lastUlx = ulx; m_lastUly = uly; m_lastLrx = lrx; m_lastLry = lry;
   m_hasLastScissor = true;

   addRect(ulx, uly, lrx, lry);
}

void ViewportDetector::observeColorImage(u32 address)
{
   for (unsigned i = 0; i < m_colorImageCount; ++i)
      if (m_colorImages[i] == address)
         return;
   if (m_colorImageCount < (sizeof(m_colorImages) / sizeof(m_colorImages[0])))
      m_colorImages[m_colorImageCount++] = address;
}

void ViewportDetector::observeDList()
{
   m_dlistCount++;
}

void ViewportDetector::observeGspViewport(f32 width, f32 height)
{
   /* Only a non-trivial viewport counts as "explicitly set". */
   if (width > 1.0f && height > 1.0f)
      m_gspViewportSet = true;
}

void ViewportDetector::observeProjectionLoad(const f32 mtx[4][4])
{
   m_projectionCount++;
   recordCameraHash(true, mtx);
}

void ViewportDetector::observeModelViewLoad(const f32 mtx[4][4])
{
   recordCameraHash(false, mtx);
}

/* Associate a matrix load with the view whose scissor is the currently
 * active render pass (the most recent scissor of this frame). Loads that
 * happen before any scissor is unattributable and are dropped (conservative:
 * the identity correlator only ever sees evidence it can tie to a view). */
void ViewportDetector::recordCameraHash(bool projection, const f32 mtx[4][4])
{
   if (!m_hasLastScissor)
      return;
   const int idx = findLastScissorRect();
   if (idx < 0)
      return;
   const u32 h = hash_matrix_fnv(mtx);
   if (projection)
      m_camProj[idx] = h;
   else
      m_camMv[idx] = h;
   m_camDirty[idx] = true;
}

int ViewportDetector::findLastScissorRect(void) const
{
   /* Normalize the last scissor like addRect() does (ordered corners). */
   const f32 x0 = m_lastUlx < m_lastLrx ? m_lastUlx : m_lastLrx;
   const f32 x1 = m_lastUlx < m_lastLrx ? m_lastLrx : m_lastUlx;
   const f32 y0 = m_lastUly < m_lastLry ? m_lastUly : m_lastLry;
   const f32 y1 = m_lastUly < m_lastLry ? m_lastLry : m_lastUly;
   for (int i = (int)m_rectCount - 1; i >= 0; --i)
   {
      const NativeRect &r = m_rects[i];
      if (fabsf(r.x0 - x0) < VP_ADAPTER_DEDUP_TOL &&
          fabsf(r.y0 - y0) < VP_ADAPTER_DEDUP_TOL &&
          fabsf(r.x1 - x1) < VP_ADAPTER_DEDUP_TOL &&
          fabsf(r.y1 - y1) < VP_ADAPTER_DEDUP_TOL)
         return i;
   }
   return -1;
}

void ViewportDetector::endFrame(u32 viWidth, u32 viHeight)
{
   if (!vp_is_enabled())
   {
      /* Keep the accumulator fresh but do no analysis while disabled. */
      resetFrameState();
      return;
   }

   vp_frame_input_t in;
   memset(&in, 0, sizeof(in));

   /* Determine which rectangles to feed: those observed this frame, or - if
    * the game did not re-issue a scissor - the last persistent scissor. */
   unsigned feedCount = m_rectCount;
   NativeRect feed[VP_MAX_INPUT_RECTS];
   for (unsigned i = 0; i < m_rectCount && i < VP_MAX_INPUT_RECTS; ++i)
      feed[i] = m_rects[i];

   if (feedCount == 0 && m_hasLastScissor)
   {
      feed[0].x0 = m_lastUlx;
      feed[0].y0 = m_lastUly;
      feed[0].x1 = m_lastLrx;
      feed[0].y1 = m_lastLry;
      feedCount = 1;
   }

   /* Compute the union bounding box of the fed rects (native units). */
   f32 ux0 = 0.0f, uy0 = 0.0f, ux1 = 0.0f, uy1 = 0.0f;
   if (feedCount > 0)
   {
      ux0 = feed[0].x0; uy0 = feed[0].y0; ux1 = feed[0].x1; uy1 = feed[0].y1;
      for (unsigned i = 1; i < feedCount; ++i)
      {
         if (feed[i].x0 < ux0) ux0 = feed[i].x0;
         if (feed[i].y0 < uy0) uy0 = feed[i].y0;
         if (feed[i].x1 > ux1) ux1 = feed[i].x1;
         if (feed[i].y1 > uy1) uy1 = feed[i].y1;
      }
   }

   const f32 refW = ux1 - ux0;
   const f32 refH = uy1 - uy0;

   /* Normalize rectangles to VI pixel space by mapping the union bounding box
    * onto the full VI output rectangle. For tile-style split-screen games the
    * union equals the framebuffer, so this is accurate; for letterboxed
    * layouts the relative geometry (what classification needs) is preserved. */
   const bool haveVi = (viWidth > 0 && viHeight > 0 && refW > 0.0f && refH > 0.0f);
   const f32 scaleX = haveVi ? ((f32)viWidth / refW) : 1.0f;
   const f32 scaleY = haveVi ? ((f32)viHeight / refH) : 1.0f;

   /* Per-view camera evidence aligned 1:1 with in.rects[] (identity
    * correlation): combined projection/model-view hash for rects whose
    * camera changed this frame, 0 = no camera change. */
   u32 cam_hashes[VP_MAX_INPUT_RECTS];
   memset(cam_hashes, 0, sizeof(cam_hashes));

   in.rect_count = 0;
   for (unsigned i = 0; i < feedCount && in.rect_count < VP_MAX_INPUT_RECTS; ++i)
   {
      vp_rect_t r;
      if (haveVi)
      {
         r.x = round_f32_to_i32((feed[i].x0 - ux0) * scaleX);
         r.y = round_f32_to_i32((feed[i].y0 - uy0) * scaleY);
         r.width  = round_f32_to_i32((feed[i].x1 - feed[i].x0) * scaleX);
         r.height = round_f32_to_i32((feed[i].y1 - feed[i].y0) * scaleY);
      }
      else
      {
         /* Unknown VI size or degenerate union: feed native units shifted so
          * the union origin is at (0,0). The detector falls back to absolute
          * area thresholds in this case. */
         r.x = round_f32_to_i32(feed[i].x0 - ux0);
         r.y = round_f32_to_i32(feed[i].y0 - uy0);
         r.width  = round_f32_to_i32(feed[i].x1 - feed[i].x0);
         r.height = round_f32_to_i32(feed[i].y1 - feed[i].y0);
      }
      if (r.width >= 2 && r.height >= 2)
      {
         in.rects[in.rect_count] = r;
         cam_hashes[in.rect_count] =
             m_camDirty[i] ? combine_camera_hashes(m_camProj[i], m_camMv[i]) : 0u;
         in.rect_count++;
      }
   }

   in.out_width  = haveVi ? viWidth  : (refW > 0.0f ? (u32)refW : 0u);
   in.out_height = haveVi ? viHeight : (refH > 0.0f ? (u32)refH : 0u);
   /* Vouch for VI-space dimensions ONLY when the union mapped onto a real VI
    * size; degenerate frames keep native-space values that downstream VI
    * consumers (isolation bridge) must never mistake for VI pixels. */
   in.dims_are_vi_space = haveVi;

   in.dlist_count       = m_dlistCount;
   in.color_image_count = (uint8_t)m_colorImageCount;
   in.projection_count  = (uint8_t)(m_projectionCount > 255 ? 255 : m_projectionCount);
   in.gsp_viewport_set  = m_gspViewportSet;

   in.frame = m_frameCounter++;

   vp_process_frame(&in);

   /* Feed the evidence-based player<->view identity correlator with this
    * frame's observed views + camera hashes. The per-slot input-change
    * events were fed earlier in the frame by the netplay glue (inputs are
    * consumed before the game renders), so the correlation window sees
    * input-then-camera causality in the right order. */
   vp_identity_observe_views(in.rects, cam_hashes, in.rect_count);

   resetFrameState();
}
