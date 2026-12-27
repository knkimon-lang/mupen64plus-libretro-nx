/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64Plus-Next - tests/test_viewport_isolation.c                     *
 *   Unit tests for the per-player renderer view-isolation geometry and      *
 *   target-state bridge (viewport_isolation.[ch]).                          *
 *                                                                         *
 *   Verifies ACTUAL behaviour of the pure mapping (crop + aspect-preserving *
 *   letterbox + clamping + degenerate fallback) and the dormant target      *
 *   state - no GPU, no emulator, deterministic.                            *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include <stdio.h>
#include <string.h>
#include "../viewport_isolation.h"

static int g_run = 0, g_failed = 0;
static const char *g_test = "";

#define CHECK(cond, msg) do { g_run++; if (!(cond)) { g_failed++; \
   fprintf(stderr, "  FAIL [%s] (line %d): %s\n", g_test, __LINE__, msg); } } while (0)

#define RUN(fn) do { g_test = #fn; printf("[RUN ] %s\n", #fn); fn(); } while (0)

#define EQ4(a, b) ((a)[0]==(b)[0] && (a)[1]==(b)[1] && (a)[2]==(b)[2] && (a)[3]==(b)[3])

/* ------------------------------------------------------------------ */
/* 1. Full-VI viewport => unchanged full-screen (single-screen safety) */
/* ------------------------------------------------------------------ */
static void test_full_viewport_is_identity(void)
{
   int32_t src[4] = {0, 0, 640, 480};
   int32_t dst[4] = {0, 0, 640, 480};
   int32_t os[4], od[4];
   /* A game that fills the VI with one view must map to the SAME coords:
    * isolation of a full-screen layout is a no-op (never crops/zooms). */
   vpi_map_viewport(src, dst, 0, 0, 640, 480, 640, 480, os, od);
   CHECK(EQ4(os, src), "full-VI viewport: source unchanged");
   CHECK(EQ4(od, dst), "full-VI viewport: destination unchanged");
}

/* ------------------------------------------------------------------ */
/* 2. Quadrant crop (top-left of a 2x2 quad layout)                   */
/* ------------------------------------------------------------------ */
static void test_quadrant_crop(void)
{
   int32_t src[4] = {0, 0, 640, 480};
   int32_t dst[4] = {0, 0, 640, 480};
   int32_t os[4], od[4];
   /* top-left quadrant: same 4:3 aspect as the screen => fills it exactly */
   vpi_map_viewport(src, dst, 0, 0, 320, 240, 640, 480, os, od);
   const int32_t es[4] = {0, 0, 320, 240};
   const int32_t ed[4] = {0, 0, 640, 480};
   CHECK(EQ4(os, es), "top-left quadrant: source cropped to TL quarter");
   CHECK(EQ4(od, ed), "top-left quadrant: 4:3 viewport fills 4:3 screen");

   /* bottom-right quadrant */
   vpi_map_viewport(src, dst, 320, 240, 320, 240, 640, 480, os, od);
   const int32_t es2[4] = {320, 240, 640, 480};
   CHECK(EQ4(os, es2), "bottom-right quadrant: source cropped to BR quarter");
}

/* ------------------------------------------------------------------ */
/* 3. Wide viewport => pillarbox (black bars top/bottom), centered    */
/* ------------------------------------------------------------------ */
static void test_wide_viewport_pillarbox(void)
{
   int32_t src[4] = {0, 0, 640, 480};
   int32_t dst[4] = {0, 0, 640, 480};
   int32_t os[4], od[4];
   /* top half of the screen: 640x240 => on-screen aspect 8:3 (wider than
    * 4:3). Fitting it must keep full width and add equal top/bottom bars. */
   vpi_map_viewport(src, dst, 0, 0, 640, 240, 640, 480, os, od);
   const int32_t es[4] = {0, 0, 640, 240};
   CHECK(EQ4(os, es), "wide viewport: source is top half");
   /* expected dst: full width, height 240 centred => y in [120,360] */
   CHECK(od[0] == 0 && od[2] == 640, "wide viewport: full width kept");
   CHECK(od[1] == 120 && od[3] == 360, "wide viewport: centred 240-tall band");
   CHECK((od[1] - dst[1]) == (dst[3] - od[3]), "wide viewport: bars symmetric");
}

/* ------------------------------------------------------------------ */
/* 4. Tall viewport => letterbox (black bars left/right), centered    */
/* ------------------------------------------------------------------ */
static void test_tall_viewport_letterbox(void)
{
   int32_t src[4] = {0, 0, 640, 480};
   int32_t dst[4] = {0, 0, 640, 480};
   int32_t os[4], od[4];
   /* left half: 320x480 => on-screen aspect 2:3 (taller than 4:3). Fitting
    * keeps full height and adds equal left/right bars. */
   vpi_map_viewport(src, dst, 0, 0, 320, 480, 640, 480, os, od);
   const int32_t es[4] = {0, 0, 320, 480};
   CHECK(EQ4(os, es), "tall viewport: source is left half");
   /* expected dst: full height, width 320 centred => x in [160,480] */
   CHECK(od[1] == 0 && od[3] == 480, "tall viewport: full height kept");
   CHECK(od[0] == 160 && od[2] == 480, "tall viewport: centred 320-wide band");
   CHECK((od[0] - dst[0]) == (dst[2] - od[2]), "tall viewport: bars symmetric");
}

/* ------------------------------------------------------------------ */
/* 5. Aspect ratio is preserved (no stretching)                       */
/* ------------------------------------------------------------------ */
static void test_aspect_preserved(void)
{
   int32_t src[4] = {0, 0, 800, 600};
   int32_t dst[4] = {10, 20, 650, 500};   /* non-origin, 640x480 window area */
   int32_t os[4], od[4];
   /* an odd viewport aspect (5:1) inside a 4:3 window: the result must not
    * be stretched - its w/h ratio must match the viewport's on-screen ratio. */
   vpi_map_viewport(src, dst, 0, 0, 640, 128, 640, 480, os, od);
   double src_aspect = (double)(os[2] - os[0]) / (double)(os[3] - os[1]);
   double dst_aspect = (double)(od[2] - od[0]) / (double)(od[3] - od[1]);
   /* viewport on-screen aspect = (640/640*640)/(128/480*480) = 640/128 = 5 */
   double want = 640.0 / 128.0;
   CHECK(src_aspect > 0 && dst_aspect > 0, "aspects positive");
   double d = dst_aspect - want; if (d < 0) d = -d;
   CHECK(d < 0.02, "destination aspect == viewport on-screen aspect (no stretch)");
   /* and the destination must equal the source aspect (uniform scale) */
   d = dst_aspect - src_aspect; if (d < 0) d = -d;
   CHECK(d < 0.02, "src and dst aspects equal (uniform, undistorted)");
}

/* ------------------------------------------------------------------ */
/* 6. Outputs stay inside their reference rects and are non-degenerate */
/* ------------------------------------------------------------------ */
static void test_outputs_bounded(void)
{
   int32_t src[4] = {5, 7, 645, 487};
   int32_t dst[4] = {3, 4, 643, 484};
   /* sweep several viewport positions; every result must be bounded + valid */
   const int32_t vps[6][4] = {
      {0, 0, 320, 240}, {320, 240, 320, 240}, {0, 0, 640, 240},
      {160, 120, 320, 240}, {0, 0, 640, 480}, {100, 100, 200, 100}
   };
   for (int i = 0; i < 6; ++i)
   {
      int32_t os[4], od[4];
      vpi_map_viewport(src, dst, vps[i][0], vps[i][1], vps[i][2], vps[i][3],
                       640, 480, os, od);
      CHECK(os[0] >= src[0] && os[1] >= src[1] && os[2] <= src[2] && os[3] <= src[3],
            "out_src within in_src");
      CHECK(os[2] > os[0] && os[3] > os[1], "out_src non-degenerate");
      CHECK(od[0] >= dst[0] && od[1] >= dst[1] && od[2] <= dst[2] && od[3] <= dst[3],
            "out_dst within in_dst");
      CHECK(od[2] > od[0] && od[3] > od[1], "out_dst non-degenerate");
   }
}

/* ------------------------------------------------------------------ */
/* 7. Degenerate / out-of-range inputs fall back to full-screen       */
/* ------------------------------------------------------------------ */
static void test_degenerate_fallback(void)
{
   int32_t src[4] = {0, 0, 640, 480};
   int32_t dst[4] = {0, 0, 640, 480};
   int32_t os[4], od[4];

   /* viewport entirely outside the VI */
   vpi_map_viewport(src, dst, 700, 0, 100, 100, 640, 480, os, od);
   CHECK(EQ4(os, src) && EQ4(od, dst), "viewport outside VI => full-screen fallback");

   /* zero-size viewport */
   vpi_map_viewport(src, dst, 0, 0, 0, 240, 640, 480, os, od);
   CHECK(EQ4(os, src) && EQ4(od, dst), "zero-width viewport => fallback");

   /* invalid VI dimensions */
   vpi_map_viewport(src, dst, 0, 0, 320, 240, 0, 480, os, od);
   CHECK(EQ4(os, src) && EQ4(od, dst), "vi_width=0 => fallback");
   vpi_map_viewport(src, dst, 0, 0, 320, 240, 640, -1, os, od);
   CHECK(EQ4(os, src) && EQ4(od, dst), "vi_height<0 => fallback");

   /* degenerate reference rects */
   int32_t bad_src[4] = {10, 10, 10, 10};
   vpi_map_viewport(bad_src, dst, 0, 0, 320, 240, 640, 480, os, od);
   CHECK(EQ4(os, bad_src), "degenerate in_src => echoed (no garbage)");

   /* viewport larger than the VI is clamped, not overflowing */
   vpi_map_viewport(src, dst, -50, -50, 1000, 1000, 640, 480, os, od);
   CHECK(os[0] >= src[0] && os[2] <= src[2] && os[3] > os[1] && os[2] > os[0],
         "oversized viewport clamped within source");
   CHECK(od[0] >= dst[0] && od[2] <= dst[2], "oversized viewport dst bounded");
}

/* ------------------------------------------------------------------ */
/* 8. Non-origin window area is respected (overscan/hoffset case)     */
/* ------------------------------------------------------------------ */
static void test_non_origin_window(void)
{
   int32_t src[4] = {0, 0, 640, 480};
   int32_t dst[4] = {20, 10, 620, 470};  /* window area offset by overscan */
   int32_t os[4], od[4];
   vpi_map_viewport(src, dst, 0, 0, 640, 240, 640, 480, os, od);
   /* result must stay inside the offset window area, centred in it */
   CHECK(od[0] >= dst[0] && od[2] <= dst[2], "dst within offset window (x)");
   CHECK(od[1] >= dst[1] && od[3] <= dst[3], "dst within offset window (y)");
   int32_t cx = (od[0] + od[2]) / 2, wcx = (dst[0] + dst[2]) / 2;
   CHECK(cx == wcx, "dst horizontally centred within window area");
}

/* ------------------------------------------------------------------ */
/* 9. Target-state bridge: dormant by default, set/clear/get          */
/* ------------------------------------------------------------------ */
static void test_target_state(void)
{
   vp_isolation_target_t t, out;

   /* dormant initially (or after a clear) */
   vpi_clear();
   memset(&out, 0xFF, sizeof(out));
   bool got = vpi_get_target(&out);
   CHECK(!got, "cleared => get reports inactive");
   CHECK(out.active == false, "cleared => out.active false");

   /* set an active target */
   memset(&t, 0, sizeof(t));
   t.active = true; t.player_slot = 2;
   t.x = 320; t.y = 0; t.width = 320; t.height = 240;
   t.vi_width = 640; t.vi_height = 480;
   vpi_set_target(&t);
   got = vpi_get_target(&out);
   CHECK(got && out.active, "set active => get reports active");
   CHECK(out.player_slot == 2 && out.x == 320 && out.y == 0 &&
         out.width == 320 && out.height == 240 &&
         out.vi_width == 640 && out.vi_height == 480,
         "set active => fields copied exactly");

   /* mutating the caller's struct after set must not affect stored target */
   t.x = 9999;
   vpi_get_target(&out);
   CHECK(out.x == 320, "target is copied (caller mutation ignored)");

   /* set with active=false clears */
   t.active = false;
   vpi_set_target(&t);
   CHECK(!vpi_get_target(&out), "set active=false => cleared");

   /* set NULL clears */
   t.active = true; vpi_set_target(&t);
   vpi_set_target(NULL);
   CHECK(!vpi_get_target(&out), "set NULL => cleared");

   /* get(NULL) must not crash */
   CHECK(!vpi_get_target(NULL), "get(NULL) safe");
}

/* ------------------------------------------------------------------ */
/* 10. Target identity fields are copied exactly (§4)                 */
/* ------------------------------------------------------------------ */
static void test_target_identity_fields(void)
{
   vp_isolation_target_t t, out;
   memset(&t, 0, sizeof(t));
   t.active = true;
   t.player_slot = 2;
   t.view_index = 1;
   t.session_id = 0xABCD1234u;
   t.profile_version = 3;
   t.generation = 9;
   t.x = 0; t.y = 240; t.width = 640; t.height = 240;
   t.vi_width = 640; t.vi_height = 480;
   vpi_set_target(&t);
   CHECK(vpi_get_target(&out) && out.active, "target active");
   CHECK(out.player_slot == 2 && out.view_index == 1, "slot/view identity copied");
   CHECK(out.session_id == 0xABCD1234u, "session identity copied");
   CHECK(out.profile_version == 3, "profile version copied");
   CHECK(out.generation == 9, "generation copied");
   CHECK(out.x == 0 && out.y == 240 && out.width == 640 && out.height == 240,
         "rect copied");
   CHECK(out.vi_width == 640 && out.vi_height == 480, "VI dims copied");
   vpi_clear();
}

/* ------------------------------------------------------------------ */
/* 11. Stale-publish rejection (vpi_publish)                          */
/* ------------------------------------------------------------------ */
static void test_publish_stale_rejection(void)
{
   vp_isolation_target_t t;
   memset(&t, 0, sizeof(t));
   t.active = true;
   t.x = 0; t.y = 0; t.width = 320; t.height = 240;
   t.vi_width = 640; t.vi_height = 480;

   /* inactive / invalid targets are never published */
   t.active = false; t.generation = 5;
   CHECK(!vpi_publish(&t), "inactive target rejected");
   t.active = true;
   t.generation = 0;
   CHECK(!vpi_publish(&t), "generation 0 rejected");
   t.generation = 5; t.vi_width = 0;
   CHECK(!vpi_publish(&t), "zero VI width rejected");
   t.vi_width = 640; t.width = 0;
   CHECK(!vpi_publish(&t), "zero rect width rejected");
   t.width = 320;

   /* monotonic generations accepted */
   CHECK(vpi_publish(&t), "gen 5 accepted (fresh baseline)");
   t.generation = 5;
   CHECK(!vpi_publish(&t), "duplicate gen 5 rejected (stale)");
   t.generation = 4;
   CHECK(!vpi_publish(&t), "older gen 4 rejected (stale)");
   t.generation = 6;
   CHECK(vpi_publish(&t), "gen 6 accepted");

   /* clear resets the baseline: an old generation becomes acceptable again
    * only after a clear (new session/ROM) */
   vpi_clear();
   t.generation = 1;
   CHECK(vpi_publish(&t), "after clear, gen 1 accepted (fresh baseline)");
   vpi_clear();
}

/* ------------------------------------------------------------------ */
/* 12. Alignment preconditions: the hook's fail-safe decision matrix  */
/* ------------------------------------------------------------------ */
static vp_isolation_target_t good_target(void)
{
   vp_isolation_target_t t;
   memset(&t, 0, sizeof(t));
   t.active = true;
   t.generation = 1;
   t.x = 0; t.y = 0; t.width = 320; t.height = 240;
   t.vi_width = 640; t.vi_height = 480;
   return t;
}

static void test_alignment_matrix(void)
{
   vp_isolation_target_t t = good_target();

   /* the happy path: non-interlaced, no offsets, full-width scanout,
    * matching VI reference => isolation may proceed */
   CHECK(vpi_check_alignment(&t, false, 0, 0, 640, 640) == VPI_ALIGN_OK,
         "aligned target => OK");

   /* inactive */
   CHECK(vpi_check_alignment(NULL, false, 0, 0, 640, 640) == VPI_ALIGN_INACTIVE,
         "NULL target => INACTIVE");
   t.active = false;
   CHECK(vpi_check_alignment(&t, false, 0, 0, 640, 640) == VPI_ALIGN_INACTIVE,
         "inactive target => INACTIVE");
   t.active = true;

   /* stale / incomplete identity */
   t.generation = 0;
   CHECK(vpi_check_alignment(&t, false, 0, 0, 640, 640) == VPI_ALIGN_STALE,
         "generation 0 => STALE");
   t.generation = 1; t.vi_height = 0;
   CHECK(vpi_check_alignment(&t, false, 0, 0, 640, 640) == VPI_ALIGN_STALE,
         "zero VI height => STALE");
   t.vi_height = 480; t.height = 0;
   CHECK(vpi_check_alignment(&t, false, 0, 0, 640, 640) == VPI_ALIGN_STALE,
         "zero rect height => STALE");
   t.height = 240;

   /* interlaced output never isolates */
   CHECK(vpi_check_alignment(&t, true, 0, 0, 640, 640) == VPI_ALIGN_INTERLACED,
         "interlaced => INTERLACED");

   /* VI origin offsets => spaces not comparable */
   CHECK(vpi_check_alignment(&t, false, 4, 0, 640, 640) == VPI_ALIGN_ORIGIN_OFFSET,
         "XoffsetLeft => ORIGIN_OFFSET");
   CHECK(vpi_check_alignment(&t, false, 0, 7, 640, 640) == VPI_ALIGN_ORIGIN_OFFSET,
         "XoffsetRight => ORIGIN_OFFSET");

   /* unknown scanout width */
   CHECK(vpi_check_alignment(&t, false, 0, 0, 640, 0) == VPI_ALIGN_SPACE_MISMATCH,
         "scanout width 0 => SPACE_MISMATCH");

   /* partial (clipped) scanout */
   CHECK(vpi_check_alignment(&t, false, 0, 0, 320, 640) == VPI_ALIGN_PARTIAL_SCANOUT,
         "src_width != vi_width => PARTIAL_SCANOUT");

   /* target VI reference != current scanout (stale/native-space dims or a
    * mid-session VI change). Note: src_width must equal scanout here so the
    * partial-scanout check does not shadow the space-mismatch check. */
   CHECK(vpi_check_alignment(&t, false, 0, 0, 320, 320) == VPI_ALIGN_SPACE_MISMATCH,
         "target vi_width(640) != scanout(320) => SPACE_MISMATCH");
   t.vi_width = 1023; /* native-space leak scenario */
   CHECK(vpi_check_alignment(&t, false, 0, 0, 640, 640) == VPI_ALIGN_SPACE_MISMATCH,
         "native-space dims (1023) => SPACE_MISMATCH");
}

/* ------------------------------------------------------------------ */

int main(void)
{
   printf("=== viewport isolation geometry + target-state tests ===\n");
   RUN(test_full_viewport_is_identity);
   RUN(test_quadrant_crop);
   RUN(test_wide_viewport_pillarbox);
   RUN(test_tall_viewport_letterbox);
   RUN(test_aspect_preserved);
   RUN(test_outputs_bounded);
   RUN(test_degenerate_fallback);
   RUN(test_non_origin_window);
   RUN(test_target_state);
   RUN(test_target_identity_fields);
   RUN(test_publish_stale_rejection);
   RUN(test_alignment_matrix);
   printf("\n=== %d checks, %d failed ===\n", g_run, g_failed);
   printf(g_failed ? "TESTS FAILED\n" : "ALL TESTS PASSED\n");
   return g_failed ? 1 : 0;
}
