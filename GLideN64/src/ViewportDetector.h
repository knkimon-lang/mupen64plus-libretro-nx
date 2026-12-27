/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64Plus-Next - ViewportDetector.h                                 *
 *   GLideN64 adapter for the split-screen / viewport detection subsystem.  *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

/*
 * ViewportDetector aggregates per-frame graphics-pipeline signals inside
 * GLideN64 and feeds them to the pure-logic viewport detection subsystem
 * (viewport/viewport.h).
 *
 * Signals collected per output frame:
 *   - Distinct RDP scissor rectangles (gDPSetScissor) - primary signal.
 *   - Distinct color-image (framebuffer) addresses (gDPSetColorImage).
 *   - Display-list execution count (RSP_ProcessDList).
 *   - gSP viewport explicitly set (gSPViewport).
 *   - Projection matrix loads (gSPMatrix, G_MTX_PROJECTION|G_MTX_LOAD).
 *
 * Threading: all observe*() methods and endFrame() are called from the
 * RSP / plugin command thread (the same thread that runs RDP_ProcessRDPList
 * and VI_UpdateScreen). No internal locking is required for those calls.
 * The detection result is read by the frontend via vp_get_result() (see
 * viewport/viewport.h); see the subsystem documentation for the threading
 * contract.
 *
 * Performance: observe*() methods perform only O(1) stores / small bounded
 * scans. endFrame() performs a bounded union-bounds computation and one call
 * into the detector. There is no per-frame allocation and no pixel access.
 */

#ifndef VIEWPORTDETECTOR_H
#define VIEWPORTDETECTOR_H

#include "Types.h"
#include "viewport.h"

class ViewportDetector
{
public:
   static ViewportDetector & get();

   /* Per-ROM / per-reset clear of all accumulated state. */
   void reset();

   /* Signal observers (called from GLideN64 hooks). */
   void observeScissor(f32 ulx, f32 uly, f32 lrx, f32 lry); /* native RDP units */
   void observeColorImage(u32 address);
   void observeDList();
   void observeGspViewport(f32 width, f32 height);
   /* Camera evidence for player<->view identity correlation: a projection
    * matrix load (also feeds the projection-split evidence counter) or a
    * model-view matrix load. Each is hashed and associated with the view
    * (scissor rect) that was the active pass at load time. */
   void observeProjectionLoad(const f32 mtx[4][4]);
   void observeModelViewLoad(const f32 mtx[4][4]);

   /* End of output frame: aggregate accumulated signals, normalize scissor
    * rectangles to VI pixel space and feed the detection subsystem. Called
    * once per VI_UpdateScreen(). viWidth / viHeight are the current VI output
    * dimensions in pixels (0 when unknown). */
   void endFrame(u32 viWidth, u32 viHeight);

   /* Convenience: current detection result snapshot. */
   void getResult(vp_detection_result_t * out) { vp_get_result(out); }

private:
   ViewportDetector();
   ViewportDetector(const ViewportDetector &) = delete;
   ViewportDetector & operator=(const ViewportDetector &) = delete;

   struct NativeRect
   {
      f32 x0, y0, x1, y1;
   };

   void addRect(f32 x0, f32 y0, f32 x1, f32 y1);
   void resetFrameState();

   /* Per-rect camera evidence for this frame (identity correlation): the
    * last projection / model-view matrix hash loaded while this rect's
    * scissor was the active render pass. m_camDirty marks rects whose
    * camera changed this frame. */
   u32          m_camProj[VP_MAX_INPUT_RECTS];
   u32          m_camMv[VP_MAX_INPUT_RECTS];
   bool         m_camDirty[VP_MAX_INPUT_RECTS];

   /* Record a matrix load against the view whose scissor is currently
    * active (the most recent scissor). No scissor yet => skipped
    * (conservative: unattributable evidence is dropped). */
   void recordCameraHash(bool projection, const f32 mtx[4][4]);
   int  findLastScissorRect(void) const;

   NativeRect   m_rects[VP_MAX_INPUT_RECTS];
   unsigned     m_rectCount;

   f32          m_lastUlx, m_lastUly, m_lastLrx, m_lastLry;
   bool         m_hasLastScissor;

   u32          m_colorImages[4];
   unsigned     m_colorImageCount;

   u32          m_dlistCount;
   bool         m_gspViewportSet;
   u32          m_projectionCount;

   u64          m_frameCounter;
};

#endif /* VIEWPORTDETECTOR_H */
