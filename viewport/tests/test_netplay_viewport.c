/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64Plus-Next - tests/test_netplay_viewport.c                       *
 *   Unit tests: netplay per-device viewport decision gates.                *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include <stdio.h>
#include <string.h>
#include "../viewport.h"
#include "../netplay_viewport.h"
#include "../viewport_identity.h"

static int g_run = 0, g_failed = 0;
static const char *g_test = "";

#define CHECK(cond, msg) do { g_run++; if (!(cond)) { g_failed++; \
   fprintf(stderr, "  FAIL [%s] %s (line %d): %s\n", g_test, #cond, __LINE__, msg); } } while (0)

#define RUN(fn) do { g_test = #fn; printf("[RUN ] %s\n", #fn); fn(); } while (0)

/* --- fixtures -------------------------------------------------------------- */

static vp_detection_result_t confirmed_2p(vp_rect_t *rects_out)
{
   vp_detection_result_t d;
   memset(&d, 0, sizeof(d));
   d.layout = VP_LAYOUT_HORIZONTAL_2P;
   d.status = VP_STATUS_CONFIRMED;
   d.viewport_count = 2;
   d.confidence = 0.9f;
   d.isolation_safe = true;
   d.viewports[0] = (vp_rect_t){0, 0, 320, 240};   /* top   */
   d.viewports[1] = (vp_rect_t){0, 240, 320, 240}; /* bottom */
   if (rects_out) { rects_out[0] = d.viewports[0]; rects_out[1] = d.viewports[1]; }
   return d;
}

static vp_profile_t verified_profile(void)
{
   vp_profile_t p;
   memset(&p, 0, sizeof(p));
   p.crc1 = 0x11111111;
   p.crc2 = 0x22222222;
   p.layout = VP_LAYOUT_HORIZONTAL_2P;
   p.viewport_count = 2;
   p.viewports[0] = (vp_rect_t){0, 0, 320, 240};
   p.viewports[1] = (vp_rect_t){0, 240, 320, 240};
   for (int i = 0; i < 4; ++i)
      p.player_to_viewport[i] = VP_PLAYER_UNKNOWN;
   p.player_to_viewport[0] = 0; /* P1 -> top */
   p.player_to_viewport[1] = 1; /* P2 -> bottom */
   p.status = (uint8_t)VP_PROFILE_VERIFIED;
   p.profile_version = 1;
   p.player_count = 2;
   p.mode = 1;
   p.coord_space = VP_COORD_VI_PIXELS;
   p.hud_behavior = VP_HUD_PER_PLAYER;
   p.aspect_behavior = VP_ASPECT_NATIVE;
   p.force_layout = false;
   return p;
}

static npv_config_t optin_on(void)
{
   npv_config_t c;
   c.experimental_optin = 1;
   return c;
}

/* --- gate tests ------------------------------------------------------------- */

static void test_gate_optin_off(void)
{
   vp_detection_result_t d = confirmed_2p(NULL);
   vp_profile_t p = verified_profile();
   npv_config_t c = optin_on();
   c.experimental_optin = 0;
   npv_target_t t;
   npv_evaluate(&d, 1, 0, &c, &p, &t);
   CHECK(!t.use_viewport, "opt-in off => fullscreen");
   CHECK(t.reason && !strcmp(t.reason, NPV_REASON_GATE_OPTIN), "reason: opt-in gate");
   CHECK(t.player_slot == -1, "no slot assigned");
}

static void test_gate_no_session(void)
{
   vp_detection_result_t d = confirmed_2p(NULL);
   vp_profile_t p = verified_profile();
   npv_config_t c = optin_on();
   npv_target_t t;
   npv_evaluate(&d, 0, 0, &c, &p, &t); /* netplay not running */
   CHECK(!t.use_viewport, "no session => fullscreen");
   CHECK(t.reason && !strcmp(t.reason, NPV_REASON_GATE_NO_SESSION), "reason: session gate");
}

static void test_gate_no_slot(void)
{
   vp_detection_result_t d = confirmed_2p(NULL);
   vp_profile_t p = verified_profile();
   npv_config_t c = optin_on();
   npv_target_t t;
   npv_evaluate(&d, 1, -1, &c, &p, &t);
   CHECK(!t.use_viewport, "no slot => fullscreen");
   CHECK(t.reason && !strcmp(t.reason, NPV_REASON_GATE_NO_SLOT), "reason: slot gate");
}

static void test_gate_no_profile(void)
{
   vp_detection_result_t d = confirmed_2p(NULL);
   npv_config_t c = optin_on();
   npv_target_t t;
   npv_evaluate(&d, 1, 0, &c, NULL, &t);
   CHECK(!t.use_viewport, "no profile => fullscreen");
   CHECK(t.reason && !strcmp(t.reason, NPV_REASON_GATE_NO_PROFILE), "reason: profile gate");
}

static void test_gate_unverified_profile(void)
{
   vp_detection_result_t d = confirmed_2p(NULL);
   vp_profile_t p = verified_profile();
   p.status = (uint8_t)VP_PROFILE_CANDIDATE; /* correlated but unvalidated => never isolates */
   npv_config_t c = optin_on();
   npv_target_t t;
   npv_evaluate(&d, 1, 0, &c, &p, &t);
   CHECK(!t.use_viewport, "unverified (CANDIDATE) profile => fullscreen");
   CHECK(t.reason && !strcmp(t.reason, NPV_REASON_GATE_NO_PROFILE), "reason: verified-profile gate");
}

static void test_gate_not_confirmed(void)
{
   vp_detection_result_t d = confirmed_2p(NULL);
   d.status = VP_STATUS_PROVISIONAL;
   vp_profile_t p = verified_profile();
   npv_config_t c = optin_on();
   npv_target_t t;
   npv_evaluate(&d, 1, 0, &c, &p, &t);
   CHECK(!t.use_viewport, "PROVISIONAL => fullscreen");
   CHECK(t.reason && !strcmp(t.reason, NPV_REASON_GATE_NOT_CONFIRMED), "reason: confirmed gate");

   d.status = VP_STATUS_UNKNOWN;
   npv_evaluate(&d, 1, 0, &c, &p, &t);
   CHECK(!t.use_viewport, "UNKNOWN => fullscreen");
}

static void test_gate_not_split_layouts(void)
{
   vp_profile_t p = verified_profile();
   npv_config_t c = optin_on();
   npv_target_t t;
   vp_layout_t bad[] = { VP_LAYOUT_NONE, VP_LAYOUT_DYNAMIC, VP_LAYOUT_CUSTOM,
                         VP_LAYOUT_UNKNOWN };
   for (unsigned i = 0; i < sizeof(bad)/sizeof(bad[0]); ++i)
   {
      vp_detection_result_t d = confirmed_2p(NULL);
      d.layout = bad[i];
      d.isolation_safe = (bad[i] == VP_LAYOUT_NONE) ? false : d.isolation_safe;
      npv_evaluate(&d, 1, 0, &c, &p, &t);
      CHECK(!t.use_viewport, "non-split layout => fullscreen");
      CHECK(t.reason && (!strcmp(t.reason, NPV_REASON_GATE_NOT_SPLIT) ||
                         !strcmp(t.reason, NPV_REASON_GATE_NOT_CONFIRMED)),
            "reason: split/confirmed gate");
   }
}

static void test_gate_layout_mismatch(void)
{
   vp_detection_result_t d = confirmed_2p(NULL);
   d.layout = VP_LAYOUT_QUAD_4P;      /* runtime says 4P... */
   d.viewport_count = 4;
   vp_profile_t p = verified_profile(); /* ...profile expects 2P-H */
   npv_config_t c = optin_on();
   npv_target_t t;
   npv_evaluate(&d, 1, 0, &c, &p, &t);
   CHECK(!t.use_viewport, "layout mismatch => fullscreen (runtime evidence wins)");
   CHECK(t.reason && !strcmp(t.reason, NPV_REASON_GATE_LAYOUT_MISMATCH),
         "reason: layout mismatch gate");
}

static void test_gate_no_mapping_for_slot(void)
{
   vp_detection_result_t d = confirmed_2p(NULL);
   vp_profile_t p = verified_profile();
   p.player_to_viewport[2] = VP_PLAYER_UNKNOWN; /* slot 2 unmapped */
   npv_config_t c = optin_on();
   npv_target_t t;
   npv_evaluate(&d, 1, 2, &c, &p, &t);
   CHECK(!t.use_viewport, "unmapped slot => fullscreen");
   CHECK(t.reason && !strcmp(t.reason, NPV_REASON_GATE_NO_MAPPING), "reason: mapping gate");
}

static void test_gate_isolation_consistency(void)
{
   vp_detection_result_t d = confirmed_2p(NULL);
   d.isolation_safe = false; /* inconsistent with CONFIRMED split: stay safe */
   vp_profile_t p = verified_profile();
   npv_config_t c = optin_on();
   npv_target_t t;
   npv_evaluate(&d, 1, 0, &c, &p, &t);
   CHECK(!t.use_viewport, "isolation_safe=false => fullscreen");
}

static void test_all_gates_pass(void)
{
   vp_detection_result_t d = confirmed_2p(NULL);
   vp_profile_t p = verified_profile();
   npv_config_t c = optin_on();
   npv_target_t t;

   npv_evaluate(&d, 1, 0, &c, &p, &t);
   CHECK(t.use_viewport, "all gates pass => viewport active");
   CHECK(t.player_slot == 0, "slot propagated");
   CHECK(t.rect.x == 0 && t.rect.y == 0 && t.rect.width == 320 && t.rect.height == 240,
         "rect from LIVE detection (top viewport)");
   CHECK(t.reason && !strcmp(t.reason, NPV_REASON_VIEWPORT_ACTIVE), "reason: active");

   /* Player 2 (slot 1) gets the bottom viewport. */
   npv_evaluate(&d, 1, 1, &c, &p, &t);
   CHECK(t.use_viewport && t.player_slot == 1, "slot 1 active");
   CHECK(t.rect.y == 240, "slot 1 -> bottom viewport");
}

static void test_geometry_fallback_to_profile(void)
{
   vp_detection_result_t d = confirmed_2p(NULL);
   d.viewports[0].width = 0;  /* detection provided no geometry for index 0 */
   d.viewports[0].height = 0;
   vp_profile_t p = verified_profile();
   npv_config_t c = optin_on();
   npv_target_t t;
   npv_evaluate(&d, 1, 0, &c, &p, &t);
   CHECK(t.use_viewport, "fallback: still active");
   CHECK(t.rect.width == 320 && t.rect.height == 240 && t.rect.y == 0,
         "fallback: profile rect used");
}

static void test_null_detection_is_safe(void)
{
   vp_profile_t p = verified_profile();
   npv_config_t c = optin_on();
   npv_target_t t;
   npv_evaluate(NULL, 1, 0, &c, &p, &t);
   CHECK(!t.use_viewport, "NULL detection => fullscreen");
   npv_evaluate(NULL, 1, 0, &c, &p, NULL); /* must not crash */
   g_run++; /* reached here without crashing */
}

/* --- profile status hierarchy (only VERIFIED may isolate) ---------------- */

static void test_gate_status_hierarchy(void)
{
   static const uint8_t statuses[] = {
      (uint8_t)VP_PROFILE_DETECTED,
      (uint8_t)VP_PROFILE_CANDIDATE,
      (uint8_t)VP_PROFILE_UNSUPPORTED,
      (uint8_t)VP_PROFILE_INVALIDATED
   };
   vp_detection_result_t d = confirmed_2p(NULL);
   npv_config_t c = optin_on();
   npv_target_t t;
   for (unsigned i = 0; i < sizeof(statuses) / sizeof(statuses[0]); ++i)
   {
      vp_profile_t p = verified_profile();
      p.status = statuses[i];
      npv_evaluate(&d, 1, 0, &c, &p, &t);
      CHECK(!t.use_viewport, "non-VERIFIED status => fullscreen");
      CHECK(t.reason && !strcmp(t.reason, NPV_REASON_GATE_NO_PROFILE),
            "reason: verified-profile gate");
      CHECK(t.view_index == -1, "no view index without isolation");
   }
   /* zero-initialized profile (status 0 == DETECTED) never enables */
   vp_profile_t pzero;
   memset(&pzero, 0, sizeof(pzero));
   pzero.crc1 = 0x11111111u;
   pzero.crc2 = 0x22222222u;
   npv_evaluate(&d, 1, 0, &c, &pzero, &t);
   CHECK(!t.use_viewport, "zero-init profile => fullscreen");
}

/* --- explicit view identity in the target --------------------------------- */

static void test_view_index_propagation(void)
{
   vp_detection_result_t d = confirmed_2p(NULL);
   vp_profile_t p = verified_profile();
   npv_config_t c = optin_on();
   npv_target_t t;

   npv_evaluate(&d, 1, 0, &c, &p, &t);
   CHECK(t.use_viewport && t.view_index == 0, "slot 0 -> view 0");
   CHECK(t.player_slot == 0, "slot echoed");

   npv_evaluate(&d, 1, 1, &c, &p, &t);
   CHECK(t.use_viewport && t.view_index == 1, "slot 1 -> view 1 (different view)");

   npv_evaluate(&d, 1, 2, &c, &p, &t); /* unmapped slot */
   CHECK(!t.use_viewport && t.view_index == -1, "unmapped slot => no view");

   npv_evaluate(&d, 0, 0, &c, &p, &t); /* no session */
   CHECK(!t.use_viewport && t.view_index == -1, "no session => no view");
}

/* --- G7: runtime identity evidence vs verified profile --------------------- */

static void test_identity_conflict_gate(void)
{
   vp_identity_reset();
   vp_detection_result_t d = confirmed_2p(NULL);
   vp_profile_t p = verified_profile(); /* slot0 -> TOP(0), slot1 -> BOTTOM(1) */
   npv_config_t c = optin_on();
   vp_rect_t rects[2] = { d.viewports[0], d.viewports[1] }; /* TOP, BOTTOM */
   npv_target_t t;

   /* (a) behavioural evidence maps slot 0 to BOTTOM, contradicting the
    * verified profile (slot0 -> TOP): runtime evidence must win =>
    * full screen with the identity-conflict reason. */
   for (int k = 0; k < VP_IDENTITY_CONFIRM; ++k)
   {
      vp_identity_input_changed(0, 0x7000u + (uint32_t)k);
      uint32_t h[2] = { 0u, 0x88000000u + (uint32_t)k }; /* BOTTOM camera */
      vp_identity_observe_views(rects, h, 2);
   }
   vp_identity_mapping_t idm;
   CHECK(vp_identity_get_mapping(0, &idm) && idm.has_candidate,
         "conflicting candidate built");
   CHECK(idm.view_index == 1, "candidate points at BOTTOM");

   npv_evaluate(&d, 1, 0, &c, &p, &t);
   CHECK(!t.use_viewport, "identity conflict => fullscreen (never contested)");
   CHECK(t.reason && !strcmp(t.reason, NPV_REASON_GATE_IDENTITY_CONFLICT),
         "reason: runtime identity conflict");

   /* slot 1 is unaffected: no candidate exists for it */
   npv_evaluate(&d, 1, 1, &c, &p, &t);
   CHECK(t.use_viewport && t.view_index == 1,
         "slot 1 unaffected by slot 0's conflict");

   /* (b) evidence SUPPORTING the profile mapping => isolation proceeds */
   vp_identity_reset();
   for (int k = 0; k < VP_IDENTITY_CONFIRM; ++k)
   {
      vp_identity_input_changed(0, 0x9000u + (uint32_t)k);
      uint32_t h[2] = { 0x99000000u + (uint32_t)k, 0u }; /* TOP camera */
      vp_identity_observe_views(rects, h, 2);
   }
   npv_evaluate(&d, 1, 0, &c, &p, &t);
   CHECK(t.use_viewport && t.view_index == 0,
         "supporting evidence => isolation proceeds on the verified view");
   CHECK(t.reason && !strcmp(t.reason, NPV_REASON_VIEWPORT_ACTIVE),
         "reason: active");

   vp_identity_reset(); /* cleanup: later tests must see clean evidence state */
}

int main(void)
{
   printf("=== netplay viewport decision unit tests ===\n");
   vp_init();
   RUN(test_gate_optin_off);
   RUN(test_gate_no_session);
   RUN(test_gate_no_slot);
   RUN(test_gate_no_profile);
   RUN(test_gate_unverified_profile);
   RUN(test_gate_not_confirmed);
   RUN(test_gate_not_split_layouts);
   RUN(test_gate_layout_mismatch);
   RUN(test_gate_no_mapping_for_slot);
   RUN(test_gate_isolation_consistency);
   RUN(test_all_gates_pass);
   RUN(test_geometry_fallback_to_profile);
   RUN(test_null_detection_is_safe);
   RUN(test_gate_status_hierarchy);
   RUN(test_view_index_propagation);
   RUN(test_identity_conflict_gate); /* touches global identity state: last */
   printf("\n=== %d checks, %d failed ===\n", g_run, g_failed);
   printf(g_failed ? "TESTS FAILED\n" : "ALL TESTS PASSED\n");
   return g_failed ? 1 : 0;
}
