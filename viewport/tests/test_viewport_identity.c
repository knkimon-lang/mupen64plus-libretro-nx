/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64Plus-Next - tests/test_viewport_identity.c                     *
 *   Unit tests for the evidence-based player<->view identity correlation.  *
 *                                                                         *
 *   Verifies ACTUAL correlation behaviour with synthetic evidence streams: *
 *   attribution, ambiguity rejection, lag windows, layout invalidation,    *
 *   reordering, reset, slot validation, and the never-VERIFIED rule.       *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include <stdio.h>
#include <string.h>
#include "../viewport_identity.h"

static int g_run = 0, g_failed = 0;
static const char *g_test = "";

#define CHECK(cond, msg) do { g_run++; if (!(cond)) { g_failed++; \
   fprintf(stderr, "  FAIL [%s] (line %d): %s\n", g_test, __LINE__, msg); } } while (0)

#define RUN(fn) do { g_test = #fn; printf("[RUN ] %s\n", #fn); fn(); } while (0)

/* Two stacked viewports (classic 2P vertical split), VI 640x480. */
static const vp_rect_t TOP = { 0,   0, 640, 240 };
static const vp_rect_t BOT = { 0, 240, 640, 240 };
static vp_rect_t g_two[2] = { TOP, BOT };

#define HASH_TOP 0xC0001001u
#define HASH_BOT 0xC0002002u

/* One input-change + observe frame. hashes[i] = camera hash for view i
 * (0 = unchanged). */
static void frame_with(int slot, uint32_t input_hash,
                       const uint32_t *hashes)
{
   if (slot >= 0)
      vp_identity_input_changed(slot, input_hash);
   vp_identity_observe_views(g_two, hashes, 2);
}

/* ------------------------------------------------------------------ */
/* 1. Basic correlation: repeated unambiguous attribution => CANDIDATE */
/* ------------------------------------------------------------------ */
static void test_basic_candidate(void)
{
   vp_identity_reset();
   for (int k = 0; k < VP_IDENTITY_CONFIRM; ++k)
   {
      uint32_t h[2] = { 0xA0000000u + (uint32_t)k, 0u }; /* only TOP changes */
      frame_with(0, 0x1000u + (uint32_t)k, h);
   }
   vp_identity_mapping_t m;
   CHECK(vp_identity_get_mapping(0, &m), "candidate established after CONFIRM events");
   CHECK(m.has_candidate, "has_candidate set");
   CHECK(m.player_slot == 0, "slot echoed");
   CHECK(m.view_index == 0, "mapped to TOP (obs index 0)");
   CHECK(m.confidence >= 60 && m.confidence <= 100, "confidence in range");
   CHECK(m.verified == false, "correlation NEVER reports verified");
   CHECK(m.events >= (uint8_t)VP_IDENTITY_CONFIRM, "event count recorded");

   /* other slot has no mapping */
   CHECK(!vp_identity_get_mapping(1, &m), "slot 1 has no candidate");
}

/* ------------------------------------------------------------------ */
/* 2. Insufficient evidence => no candidate                            */
/* ------------------------------------------------------------------ */
static void test_insufficient_evidence(void)
{
   vp_identity_reset();
   for (int k = 0; k < VP_IDENTITY_CONFIRM - 1; ++k)
   {
      uint32_t h[2] = { 0xB0000000u + (uint32_t)k, 0u };
      frame_with(0, 0x2000u + (uint32_t)k, h);
   }
   vp_identity_mapping_t m;
   CHECK(!vp_identity_get_mapping(0, &m),
         "one event short of CONFIRM => no candidate");
}

/* ------------------------------------------------------------------ */
/* 3. Ambiguity: both cameras changing => NO evidence                  */
/* ------------------------------------------------------------------ */
static void test_ambiguous_no_evidence(void)
{
   vp_identity_reset();
   for (int k = 0; k < 2 * VP_IDENTITY_CONFIRM; ++k)
   {
      uint32_t h[2] = { 0xD0000000u + (uint32_t)k, 0xE0000000u + (uint32_t)k };
      frame_with(0, 0x3000u + (uint32_t)k, h); /* BOTH change: ambiguous */
   }
   vp_identity_mapping_t m;
   CHECK(!vp_identity_get_mapping(0, &m),
         "ambiguous (multi-view) camera changes never create evidence");
}

/* ------------------------------------------------------------------ */
/* 4. Camera changes without input => no evidence (cutscene guard)    */
/* ------------------------------------------------------------------ */
static void test_camera_without_input(void)
{
   vp_identity_reset();
   for (int k = 0; k < 3 * VP_IDENTITY_CONFIRM; ++k)
   {
      uint32_t h[2] = { 0xF0000000u + (uint32_t)k, 0u };
      vp_identity_observe_views(g_two, h, 2); /* no input event */
   }
   vp_identity_mapping_t m;
   CHECK(!vp_identity_get_mapping(0, &m),
         "camera motion without input change creates no evidence");
}

/* ------------------------------------------------------------------ */
/* 5. Identical input hash is not a change                             */
/* ------------------------------------------------------------------ */
static void test_same_input_hash_ignored(void)
{
   vp_identity_reset();
   uint32_t h[2] = { 0x11110000u, 0u };
   frame_with(0, 0x42u, h);              /* one clean event */
   vp_identity_mapping_t m;
   CHECK(!vp_identity_get_mapping(0, &m), "single event is not a candidate");

   /* same hash again => ignored, no new window => camera change uncredited */
   uint32_t h2[2] = { 0x22220000u, 0u };
   frame_with(0, 0x42u, h2);             /* same input hash: ignored */
   CHECK(!vp_identity_get_mapping(0, &m), "repeated identical input creates no window");

   /* different hash opens a window again => 2nd clean event */
   uint32_t h3[2] = { 0x33330000u, 0u };
   frame_with(0, 0x43u, h3);
   CHECK(!vp_identity_get_mapping(0, &m), "still below CONFIRM");
}

/* ------------------------------------------------------------------ */
/* 6. Lag window: response within LAG frames credits; beyond => not  */
/* ------------------------------------------------------------------ */
static void test_lag_window(void)
{
   vp_identity_reset();
   /* response on the 3rd observed frame after input (F+2): inside window */
   vp_identity_input_changed(0, 0x50u);
   uint32_t none[2] = { 0u, 0u };
   uint32_t topchg[2] = { 0x60000001u, 0u };
   vp_identity_observe_views(g_two, none, 2);   /* F+0: nothing */
   vp_identity_observe_views(g_two, none, 2);   /* F+1: nothing */
   vp_identity_observe_views(g_two, topchg, 2); /* F+2: response inside LAG */
   vp_identity_mapping_t m;
   CHECK(!vp_identity_get_mapping(0, &m), "one event is not a candidate yet");

   /* build the rest with in-window responses */
   for (int k = 1; k < VP_IDENTITY_CONFIRM; ++k)
   {
      vp_identity_input_changed(0, 0x60u + (uint32_t)k);
      vp_identity_observe_views(g_two, none, 2);
      uint32_t hc[2] = { 0x70000000u + (uint32_t)k, 0u };
      vp_identity_observe_views(g_two, hc, 2);
   }
   CHECK(vp_identity_get_mapping(0, &m) && m.view_index == 0,
         "responses within the lag window accumulate");

   /* response 3 frames after input => window expired => no credit */
   vp_identity_reset();
   for (int k = 0; k < 2 * VP_IDENTITY_CONFIRM; ++k)
   {
      vp_identity_input_changed(0, 0x80u + (uint32_t)k);
      vp_identity_observe_views(g_two, none, 2);
      vp_identity_observe_views(g_two, none, 2);
      vp_identity_observe_views(g_two, none, 2); /* window expires here */
      uint32_t late[2] = { 0x90000000u + (uint32_t)k, 0u };
      vp_identity_observe_views(g_two, late, 2); /* too late */
   }
   CHECK(!vp_identity_get_mapping(0, &m),
         "camera response beyond the lag window creates no evidence");
}

/* ------------------------------------------------------------------ */
/* 7. Competing evidence blocks the candidate                          */
/* ------------------------------------------------------------------ */
static void test_competing_evidence(void)
{
   vp_identity_reset();
   for (int k = 0; k < VP_IDENTITY_CONFIRM + 2; ++k)
   {
      uint32_t h[2] = { 0xA1000000u + (uint32_t)k, 0u };
      frame_with(0, 0x9000u + (uint32_t)k, h); /* TOP credits slot 0 */
   }
   vp_identity_mapping_t m;
   CHECK(vp_identity_get_mapping(0, &m), "clean TOP attribution => candidate");

   /* now 2 events attribute slot 0 to BOTTOM (conflicting) */
   for (int k = 0; k < 2; ++k)
   {
      uint32_t h[2] = { 0u, 0xB2000000u + (uint32_t)k };
      frame_with(0, 0xA000u + (uint32_t)k, h);
   }
   CHECK(!vp_identity_get_mapping(0, &m),
         "competing view evidence (>CONFLICT_MAX) blocks the candidate");
}

/* ------------------------------------------------------------------ */
/* 8. Layout change invalidates accumulated evidence                   */
/* ------------------------------------------------------------------ */
static void test_layout_change_invalidates(void)
{
   vp_identity_reset();
   for (int k = 0; k < VP_IDENTITY_CONFIRM; ++k)
   {
      uint32_t h[2] = { 0xC1000000u + (uint32_t)k, 0u };
      frame_with(0, 0xB000u + (uint32_t)k, h);
   }
   vp_identity_mapping_t m;
   CHECK(vp_identity_get_mapping(0, &m), "candidate before layout change");

   /* layout changes: views move/resize beyond continuity tolerance */
   vp_rect_t moved[2] = { { 100, 50, 200, 150 }, { 400, 300, 200, 150 } };
   vp_identity_observe_views(moved, NULL, 2);
   CHECK(!vp_identity_get_mapping(0, &m),
         "layout change invalidates the mapping (no stale leaks)");
   /* old views age out after the 2-frame absence grace; the new layout is
    * then the only tracked set */
   vp_identity_observe_views(moved, NULL, 2);
   CHECK(vp_identity_view_count() == 2, "old layout dropped, new layout tracked");
}

/* ------------------------------------------------------------------ */
/* 9. Observation-order shuffle keeps the mapping (geometry, not order)*/
/* ------------------------------------------------------------------ */
static void test_order_shuffle_stable(void)
{
   vp_identity_reset();
   for (int k = 0; k < VP_IDENTITY_CONFIRM; ++k)
   {
      uint32_t h[2] = { 0xD1000000u + (uint32_t)k, 0u };
      frame_with(0, 0xC000u + (uint32_t)k, h);
   }
   vp_identity_mapping_t m;
   CHECK(vp_identity_get_mapping(0, &m) && m.view_index == 0,
         "candidate on TOP (obs index 0)");

   /* same rects, observed in reversed order => mapping follows the GEOMETRY */
   vp_rect_t rev[2] = { BOT, TOP };
   uint32_t hz[2] = { 0u, 0u };
   vp_identity_observe_views(rev, hz, 2);
   CHECK(vp_identity_get_mapping(0, &m), "mapping survives order shuffle");
   CHECK(m.view_index == 1, "view_index tracks TOP's new obs index (1)");
}

/* ------------------------------------------------------------------ */
/* 10. Camera CONTENTS swapping between fixed positions: no false      */
/*     evidence (ambiguous), and the stale candidate gets blocked by   */
/*     competing evidence once the real attribution changes.           */
/*     (Views are tracked by screen-position geometry; a game that moves*/
/*     camera A to the bottom region makes the BOTTOM camera react to  */
/*     P1 - correlation must follow the behaviour, and the old          */
/*     P1->TOP mapping must not survive unchallenged.)                 */
/* ------------------------------------------------------------------ */
static void test_camera_content_swap(void)
{
   vp_identity_reset();
   for (int k = 0; k < VP_IDENTITY_CONFIRM; ++k)
   {
      uint32_t h[2] = { 0xE1000000u + (uint32_t)k, 0u };
      frame_with(0, 0xD000u + (uint32_t)k, h);
   }
   vp_identity_mapping_t m;
   CHECK(vp_identity_get_mapping(0, &m), "candidate before camera swap");

   /* both cameras change in one frame (contents exchange): ambiguous =>
    * no new evidence, and the existing candidate is untouched */
   uint32_t h[2] = { 0xBEEF0001u, 0xBEEF0002u };
   vp_identity_input_changed(0, 0xEEE0u);
   vp_identity_observe_views(g_two, h, 2);
   CHECK(vp_identity_get_mapping(0, &m) && m.view_index == 0,
         "ambiguous frame creates no evidence; old candidate stands");

   /* now P1 steers and the BOTTOM camera reacts consistently (the camera
    * really moved): competing evidence must block the stale TOP mapping */
   for (int k = 0; k < VP_IDENTITY_CONFIRM + 2; ++k)
   {
      uint32_t hb[2] = { 0u, 0xC0FF0000u + (uint32_t)k };
      frame_with(0, 0xF100u + (uint32_t)k, hb);
   }
   CHECK(!vp_identity_get_mapping(0, &m),
         "stale candidate blocked once competing evidence dominates");
}

/* ------------------------------------------------------------------ */
/* 11. View disappearance / framebuffer recreation                     */
/* ------------------------------------------------------------------ */
static void test_disappearance_and_reset(void)
{
   vp_identity_reset();
   for (int k = 0; k < VP_IDENTITY_CONFIRM; ++k)
   {
      uint32_t h[2] = { 0xF1000000u + (uint32_t)k, 0u };
      frame_with(0, 0xE000u + (uint32_t)k, h);
   }
   vp_identity_mapping_t m;
   CHECK(vp_identity_get_mapping(0, &m), "candidate established");

   /* one empty frame: transient, view kept (absent=1) */
   vp_identity_observe_views(NULL, NULL, 0);
   CHECK(vp_identity_view_count() == 2, "one empty frame keeps views");

   /* second empty frame: views removed => layout change => invalidate */
   vp_identity_observe_views(NULL, NULL, 0);
   CHECK(vp_identity_view_count() == 0, "two empty frames drop views");
   CHECK(!vp_identity_get_mapping(0, &m), "dropped views invalidate mapping");

   /* explicit reset (ROM change / recreation) */
   for (int k = 0; k < VP_IDENTITY_CONFIRM; ++k)
   {
      uint32_t h[2] = { 0x12000000u + (uint32_t)k, 0u };
      frame_with(0, 0xF000u + (uint32_t)k, h);
   }
   CHECK(vp_identity_get_mapping(0, &m), "candidate rebuilt after reset cycle");
   vp_identity_reset();
   CHECK(vp_identity_view_count() == 0, "reset clears tracked views");
   CHECK(!vp_identity_get_mapping(0, &m), "reset clears candidates");
}

/* ------------------------------------------------------------------ */
/* 12. Host and client (different slots) map to DIFFERENT views        */
/* ------------------------------------------------------------------ */
static void test_two_slots_different_views(void)
{
   vp_identity_reset();
   for (int k = 0; k < VP_IDENTITY_CONFIRM; ++k)
   {
      uint32_t h[2] = { 0xA2000000u + (uint32_t)k, 0u };
      frame_with(0, 0x1100u + (uint32_t)k, h); /* P1 steers: TOP reacts */
   }
   for (int k = 0; k < VP_IDENTITY_CONFIRM; ++k)
   {
      uint32_t h[2] = { 0u, 0xB3000000u + (uint32_t)k };
      frame_with(1, 0x2200u + (uint32_t)k, h); /* P2 steers: BOT reacts */
   }
   vp_identity_mapping_t m0, m1;
   CHECK(vp_identity_get_mapping(0, &m0), "slot 0 candidate");
   CHECK(vp_identity_get_mapping(1, &m1), "slot 1 candidate");
   CHECK(m0.view_index == 0 && m1.view_index == 1,
         "slot 0 -> TOP, slot 1 -> BOT (distinct views)");
   CHECK(!m0.verified && !m1.verified, "neither is verified from correlation");
}

/* ------------------------------------------------------------------ */
/* 13. Slot/API validation and NULL safety                             */
/* ------------------------------------------------------------------ */
static void test_validation_and_safety(void)
{
   vp_identity_reset();
   vp_identity_mapping_t m;

   vp_identity_input_changed(-1, 1);
   vp_identity_input_changed(4, 1);
   CHECK(!vp_identity_get_mapping(-1, &m), "negative slot rejected");
   CHECK(!vp_identity_get_mapping(4, &m), "slot >= MAX rejected");
   CHECK(!vp_identity_get_mapping(0, NULL), "NULL out rejected (no crash)");

   /* NULL cam_hashes and oversized count are safe */
   vp_identity_observe_views(g_two, NULL, 2);
   vp_rect_t big[6] = { TOP, BOT, TOP, BOT, TOP, BOT };
   vp_identity_observe_views(big, NULL, 6); /* clamped to MAX */
   CHECK(vp_identity_view_count() <= VP_IDENTITY_MAX_VIEWS, "count clamped");

   /* degenerate rects are never tracked */
   vp_identity_reset();
   vp_rect_t degen[1] = { { 5, 5, 0, 0 } };
   vp_identity_observe_views(degen, NULL, 1);
   /* zero-size rect: rects_close rejects zero sizes; it is still tracked as a
    * new view (allocation happens before matching) but can never gain
    * evidence with cam_hashes=NULL - just ensure no crash and bounded state */
   CHECK(vp_identity_view_count() <= VP_IDENTITY_MAX_VIEWS, "degenerate safe");
}

/* ------------------------------------------------------------------ */
/* 14. Confidence grows with evidence and saturates                    */
/* ------------------------------------------------------------------ */
static void test_confidence_growth(void)
{
   vp_identity_reset();
   uint8_t prev = 0;
   for (int k = 0; k < VP_IDENTITY_CONFIRM + 8; ++k)
   {
      uint32_t h[2] = { 0x51000000u + (uint32_t)k, 0u };
      frame_with(0, 0x3100u + (uint32_t)k, h);
      vp_identity_mapping_t m;
      if (vp_identity_get_mapping(0, &m))
      {
         CHECK(m.confidence >= prev, "confidence monotonic");
         CHECK(m.confidence <= 100, "confidence capped at 100");
         prev = m.confidence;
      }
   }
   CHECK(prev == 100, "confidence saturates at 100 with strong evidence");
}

/* ------------------------------------------------------------------ */

int main(void)
{
   printf("=== viewport identity correlation tests ===\n");
   RUN(test_basic_candidate);
   RUN(test_insufficient_evidence);
   RUN(test_ambiguous_no_evidence);
   RUN(test_camera_without_input);
   RUN(test_same_input_hash_ignored);
   RUN(test_lag_window);
   RUN(test_competing_evidence);
   RUN(test_layout_change_invalidates);
   RUN(test_order_shuffle_stable);
   RUN(test_camera_content_swap);
   RUN(test_disappearance_and_reset);
   RUN(test_two_slots_different_views);
   RUN(test_validation_and_safety);
   RUN(test_confidence_growth);
   printf("\n=== %d checks, %d failed ===\n", g_run, g_failed);
   printf(g_failed ? "TESTS FAILED\n" : "ALL TESTS PASSED\n");
   return g_failed ? 1 : 0;
}
