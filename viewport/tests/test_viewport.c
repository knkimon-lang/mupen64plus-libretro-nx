/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64Plus-Next - tests/test_viewport.c                             *
 *   Unit tests for the split-screen / viewport detection subsystem.      *
 *                                                                         *
 *   Standalone: no emulator, no video plugin, no GPU required. Build with *
 *   `make` in this directory (see tests/Makefile).                        *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "../viewport.h"
#include "../viewport_isolation.h"

/* ------------------------------------------------------------------ */
/* Minimal test harness                                                */
/* ------------------------------------------------------------------ */

static int g_tests_run = 0;
static int g_tests_failed = 0;
static const char *g_current_test = "";

#define CHECK(cond, msg)                                                     \
   do {                                                                       \
      g_tests_run++;                                                          \
      if (!(cond)) {                                                          \
         g_tests_failed++;                                                    \
         fprintf(stderr, "  FAIL [%s] %s (line %d): %s\n",                    \
                 g_current_test, #cond, __LINE__, msg);                       \
      }                                                                        \
   } while (0)

#define CHECK_EQ_INT(actual, expected, msg)                                   \
   do {                                                                       \
      g_tests_run++;                                                          \
      long _a = (long)(actual), _e = (long)(expected);                        \
      if (_a != _e) {                                                         \
         g_tests_failed++;                                                    \
         fprintf(stderr, "  FAIL [%s] %s (line %d): got %ld, expected %ld\n", \
                 g_current_test, #actual, __LINE__, _a, _e);                  \
      }                                                                        \
   } while (0)

#define RUN_TEST(fn)                                                          \
   do {                                                                       \
      g_current_test = #fn;                                                   \
      printf("[RUN ] %s\n", #fn);                                             \
      fn();                                                                   \
   } while (0)

/* ------------------------------------------------------------------ */
/* Helpers                                                              */
/* ------------------------------------------------------------------ */

/* Reference output resolution used across the tests (2x native 320x240). */
#define OUT_W 640
#define OUT_H 480

/* Build a vp_rect_t initializer (the struct is flat). */
#define RECT(x, y, w, h) { (int32_t)(x), (int32_t)(y), (int32_t)(w), (int32_t)(h) }

static void feed_frame(const vp_rect_t *rects, unsigned n,
                       uint32_t dlist, uint8_t color_images,
                       uint8_t projections, bool gsp_set, uint64_t frame)
{
   vp_frame_input_t in;
   memset(&in, 0, sizeof(in));
   in.rect_count = (uint8_t)(n > VP_MAX_VIEWPORTS ? VP_MAX_VIEWPORTS : n);
   for (unsigned i = 0; i < in.rect_count; ++i)
      in.rects[i] = rects[i];
   in.out_width = OUT_W;
   in.out_height = OUT_H;
   in.dlist_count = dlist;
   in.color_image_count = color_images;
   in.projection_count = projections;
   in.gsp_viewport_set = gsp_set;
   in.frame = frame;
   vp_process_frame(&in);
}

/* Feed the same frame content `count` times, advancing the frame counter. */
static void feed_n(const vp_rect_t *rects, unsigned n, unsigned count,
                   uint32_t dlist, uint8_t color_images, uint8_t projections,
                   bool gsp_set, uint64_t *frame)
{
   for (unsigned i = 0; i < count; ++i)
      feed_frame(rects, n, dlist, color_images, projections, gsp_set, (*frame)++);
}

static void setup_game(const char *goodname, uint32_t crc1, uint32_t crc2,
                       uint8_t db_match)
{
   vp_game_info_t info;
   memset(&info, 0, sizeof(info));
   snprintf(info.goodname, sizeof(info.goodname), "%s", goodname);
   info.crc1 = crc1;
   info.crc2 = crc2;
   info.db_match = db_match;
   info.country_code = 0x02; /* US */
   vp_set_game_info(&info);
}

/* ------------------------------------------------------------------ */
/* Tests: layout classification                                         */
/* ------------------------------------------------------------------ */

static void test_no_split_screen(void)
{
   /* A single full-screen viewport must classify as NONE. */
   vp_reset();
   setup_game("Super Mario 64", 0x12345678, 0x9ABCDEF0, 2);

   vp_rect_t full = RECT(0, 0, OUT_W, OUT_H);
   uint64_t frame = 0;
   feed_n(&full, 1, 30, 1, 1, 1, false, &frame);

   vp_detection_result_t r;
   vp_get_result(&r);
   CHECK_EQ_INT(r.layout, VP_LAYOUT_NONE, "single fullscreen => NONE");
   CHECK_EQ_INT(r.status, VP_STATUS_CONFIRMED, "stable single viewport => CONFIRMED");
   CHECK(!r.isolation_safe, "NONE must never be isolation-safe");
   CHECK_EQ_INT(r.viewport_count, 1, "NONE reports one viewport");
}

static void test_horizontal_2p(void)
{
   /* Two vertically stacked viewports (top/bottom) => HORIZONTAL_2P. */
   vp_reset();
   setup_game("Mario Kart 64", 0x11111111, 0x22222222, 2);

   vp_rect_t rects[2] = {
      RECT(0,         0,         OUT_W, OUT_H / 2), /* top    */
      RECT(0, OUT_H / 2, OUT_W, OUT_H / 2)          /* bottom */
   };
   uint64_t frame = 0;
   feed_n(rects, 2, 40, 2, 1, 2, true, &frame);

   vp_detection_result_t r;
   vp_get_result(&r);
   CHECK_EQ_INT(r.layout, VP_LAYOUT_HORIZONTAL_2P, "stacked => HORIZONTAL_2P");
   CHECK_EQ_INT(r.status, VP_STATUS_CONFIRMED, "stable 2P => CONFIRMED");
   CHECK(r.isolation_safe, "confirmed 2P must be isolation-safe");
   CHECK_EQ_INT(r.viewport_count, 2, "2 viewports");
   CHECK(r.evidence & VP_EV_SCISSOR_TILING, "scissor tiling evidence");
   CHECK(r.evidence & VP_EV_GRID_ALIGNED, "grid aligned evidence");
   CHECK(r.evidence & VP_EV_TEMPORAL_STABILITY, "temporal stability evidence");
   /* Player mapping: P1 = top, P2 = bottom. */
   CHECK_EQ_INT(r.player_to_viewport[0], 0, "P1 -> top viewport");
   CHECK_EQ_INT(r.player_to_viewport[1], 1, "P2 -> bottom viewport");
}

static void test_vertical_2p(void)
{
   /* Two horizontally arranged viewports (left/right) => VERTICAL_2P. */
   vp_reset();
   setup_game("Crash Team Racing", 0x33333333, 0x44444444, 2);

   vp_rect_t rects[2] = {
      RECT(0,         0, OUT_W / 2, OUT_H), /* left  */
      RECT(OUT_W / 2, 0, OUT_W / 2, OUT_H)  /* right */
   };
   uint64_t frame = 0;
   feed_n(rects, 2, 40, 2, 1, 2, true, &frame);

   vp_detection_result_t r;
   vp_get_result(&r);
   CHECK_EQ_INT(r.layout, VP_LAYOUT_VERTICAL_2P, "side-by-side => VERTICAL_2P");
   CHECK_EQ_INT(r.status, VP_STATUS_CONFIRMED, "stable 2P => CONFIRMED");
   CHECK(r.isolation_safe, "confirmed 2P must be isolation-safe");
   /* Player mapping: P1 = left, P2 = right. */
   CHECK_EQ_INT(r.player_to_viewport[0], 0, "P1 -> left viewport");
   CHECK_EQ_INT(r.player_to_viewport[1], 1, "P2 -> right viewport");
}

static void test_quad_4p(void)
{
   /* Four viewports in a 2x2 grid => QUAD_4P. */
   vp_reset();
   setup_game("GoldenEye 007", 0x55555555, 0x66666666, 2);

   int hw = OUT_W / 2, hh = OUT_H / 2;
   vp_rect_t rects[4] = {
      RECT(0,    0,    hw, hh), /* top-left     */
      RECT(hw,   0,    hw, hh), /* top-right    */
      RECT(0,    hh,   hw, hh), /* bottom-left  */
      RECT(hw,   hh,   hw, hh)  /* bottom-right */
   };
   uint64_t frame = 0;
   feed_n(rects, 4, 40, 4, 1, 4, true, &frame);

   vp_detection_result_t r;
   vp_get_result(&r);
   CHECK_EQ_INT(r.layout, VP_LAYOUT_QUAD_4P, "2x2 grid => QUAD_4P");
   CHECK_EQ_INT(r.status, VP_STATUS_CONFIRMED, "stable 4P => CONFIRMED");
   CHECK(r.isolation_safe, "confirmed 4P must be isolation-safe");
   CHECK_EQ_INT(r.viewport_count, 4, "4 viewports");
   CHECK(r.evidence & VP_EV_GRID_ALIGNED, "grid aligned evidence");
}

static void test_three_player(void)
{
   /* Three viewports => THREE_PLAYER. */
   vp_reset();
   setup_game("Three Player Hack", 0x77777777, 0x88888888, 0);

   vp_rect_t rects[3] = {
      RECT(0,       0,         OUT_W,     OUT_H / 3),
      RECT(0, OUT_H / 3, OUT_W / 2, (OUT_H * 2) / 3),
      RECT(OUT_W / 2, OUT_H / 3, OUT_W / 2, (OUT_H * 2) / 3)
   };
   uint64_t frame = 0;
   feed_n(rects, 3, 40, 3, 1, 3, true, &frame);

   vp_detection_result_t r;
   vp_get_result(&r);
   CHECK_EQ_INT(r.layout, VP_LAYOUT_THREE_PLAYER, "3 viewports => THREE_PLAYER");
   CHECK_EQ_INT(r.viewport_count, 3, "3 viewports");
   CHECK(r.isolation_safe, "confirmed 3P must be isolation-safe");
}

static void test_dynamic_layout(void)
{
   /* A game alternating between 2P stacked and 4P must be DYNAMIC and never
    * isolation-safe. */
   vp_reset();
   setup_game("Dynamic Racer", 0x99999999, 0xAAAAAAAA, 0);

   int hw = OUT_W / 2, hh = OUT_H / 2;
   vp_rect_t two[2] = {
      RECT(0, 0,  OUT_W, hh),
      RECT(0, hh, OUT_W, hh)
   };
   vp_rect_t four[4] = {
      RECT(0,  0,  hw, hh),
      RECT(hw, 0,  hw, hh),
      RECT(0,  hh, hw, hh),
      RECT(hw, hh, hw, hh)
   };

   uint64_t frame = 0;
   /* Alternate 2P / 4P blocks to populate the stability window with both. */
   for (int block = 0; block < 6; ++block)
   {
      if (block % 2 == 0)
         feed_n(two, 2, 10, 2, 1, 2, true, &frame);
      else
         feed_n(four, 4, 10, 4, 1, 4, true, &frame);
   }

   vp_detection_result_t r;
   vp_get_result(&r);
   CHECK_EQ_INT(r.layout, VP_LAYOUT_DYNAMIC, "alternating layouts => DYNAMIC");
   CHECK(!r.isolation_safe, "DYNAMIC must never be isolation-safe");
}

static void test_menu_hud_false_positives(void)
{
   /* Full-screen scene + a small HUD/minimap must stay NONE (no false
    * split-screen). */
   vp_reset();
   setup_game("Zelda: Ocarina of Time", 0xBBBBBBBB, 0xCCCCCCCC, 2);

   vp_rect_t rects[3] = {
      RECT(0,   0,   OUT_W, OUT_H), /* full-screen scene       */
      RECT(560, 20,  60,    60),    /* tiny minimap (filtered) */
      RECT(10,  440, 120,   30)     /* tiny status bar (filtered) */
   };
   uint64_t frame = 0;
   feed_n(rects, 3, 30, 1, 1, 1, false, &frame);

   vp_detection_result_t r;
   vp_get_result(&r);
   CHECK_EQ_INT(r.layout, VP_LAYOUT_NONE, "fullscreen + tiny HUD => NONE");
   CHECK(!r.isolation_safe, "NONE never isolation-safe");
}

static void test_hud_panel_over_viewport(void)
{
   /* A 2P split with a larger HUD panel drawn inside the top viewport must
    * still be HORIZONTAL_2P (the panel is suppressed as an overlay). */
   vp_reset();
   setup_game("Split With Panel", 0xDDDDDDDD, 0xEEEEEEEE, 0);

   int hh = OUT_H / 2;
   vp_rect_t rects[3] = {
      RECT(0, 0,        OUT_W, hh),    /* top viewport    */
      RECT(0, hh,       OUT_W, hh),    /* bottom viewport */
      RECT(0, hh - 60,  OUT_W, 60)     /* HUD panel inside top viewport */
   };
   uint64_t frame = 0;
   feed_n(rects, 3, 40, 2, 1, 2, true, &frame);

   vp_detection_result_t r;
   vp_get_result(&r);
   CHECK_EQ_INT(r.layout, VP_LAYOUT_HORIZONTAL_2P,
                "HUD panel inside viewport suppressed => HORIZONTAL_2P");
   CHECK_EQ_INT(r.viewport_count, 2, "only the two real viewports remain");
}

static void test_fullscreen_clear_plus_split(void)
{
   /* A full-screen clear rect plus two viewports must yield HORIZONTAL_2P,
    * not THREE_PLAYER (the clear is background, not a viewport). */
   vp_reset();
   setup_game("Clear Plus Split", 0x12121212, 0x34343434, 0);

   int hh = OUT_H / 2;
   vp_rect_t rects[3] = {
      RECT(0, 0,  OUT_W, OUT_H), /* full-screen clear (background) */
      RECT(0, 0,  OUT_W, hh),    /* top viewport    */
      RECT(0, hh, OUT_W, hh)     /* bottom viewport */
   };
   uint64_t frame = 0;
   feed_n(rects, 3, 40, 2, 1, 2, true, &frame);

   vp_detection_result_t r;
   vp_get_result(&r);
   CHECK_EQ_INT(r.layout, VP_LAYOUT_HORIZONTAL_2P,
                "fullscreen clear ignored => HORIZONTAL_2P");
   CHECK_EQ_INT(r.viewport_count, 2, "clear not counted as viewport");
}

/* ------------------------------------------------------------------ */
/* Tests: game identification                                          */
/* ------------------------------------------------------------------ */

static void test_unknown_game(void)
{
   vp_reset();
   /* db_match = 0 => not in database. */
   vp_game_info_t info;
   memset(&info, 0, sizeof(info));
   snprintf(info.goodname, sizeof(info.goodname), "Homebrew Game (unknown rom)");
   info.crc1 = 0;
   info.crc2 = 0;
   info.db_match = 0;
   vp_set_game_info(&info);

   vp_game_info_t out;
   vp_get_game_info(&out);
   CHECK(out.flags & VP_GAME_FLAG_UNKNOWN_DB, "unknown ROM flag set");
   CHECK(out.id[0] != '\0', "unknown ROM still gets an id");
   /* Detection must still work for unknown games (automatic mode). */
   vp_rect_t rects[2] = {
      RECT(0, 0, OUT_W, OUT_H / 2),
      RECT(0, OUT_H / 2, OUT_W, OUT_H / 2)
   };
   uint64_t frame = 0;
   feed_n(rects, 2, 40, 2, 1, 2, true, &frame);
   vp_detection_result_t r;
   vp_get_result(&r);
   CHECK_EQ_INT(r.layout, VP_LAYOUT_HORIZONTAL_2P,
                "unknown game still detected automatically");
}

static void test_modified_rom_identifier(void)
{
   vp_reset();
   /* CRC matches a known game but MD5 differs => modified / hacked ROM. */
   vp_game_info_t info;
   memset(&info, 0, sizeof(info));
   snprintf(info.goodname, sizeof(info.goodname), "GoldenEye 007");
   info.crc1 = 0x55555555;
   info.crc2 = 0x66666666;
   info.db_match = 1; /* CRC-only match */
   snprintf(info.md5, sizeof(info.md5), "deadbeefdeadbeefdeadbeefdeadbeef");
   vp_set_game_info(&info);

   vp_game_info_t out;
   vp_get_game_info(&out);
   CHECK(out.flags & VP_GAME_FLAG_MODIFIED, "modified ROM flag set");
   CHECK(!(out.flags & VP_GAME_FLAG_UNKNOWN_DB), "modified ROM is known by CRC");
}

static void test_homebrew_identifier(void)
{
   vp_reset();
   vp_game_info_t info;
   memset(&info, 0, sizeof(info));
   snprintf(info.goodname, sizeof(info.goodname), "My Homebrew (unknown rom)");
   info.cartridge_id = 0x4445; /* advanced homebrew header */
   info.db_match = 0;
   vp_set_game_info(&info);

   vp_game_info_t out;
   vp_get_game_info(&out);
   CHECK(out.flags & VP_GAME_FLAG_HOMEBREW, "homebrew flag set");
   CHECK(out.flags & VP_GAME_FLAG_UNKNOWN_DB, "homebrew unknown-db flag set");
}

static void test_revision_identifier(void)
{
   vp_reset();
   vp_game_info_t info;
   memset(&info, 0, sizeof(info));
   snprintf(info.goodname, sizeof(info.goodname), "Mario Kart 64");
   info.crc1 = 0x11111111;
   info.crc2 = 0x22222222;
   info.country_code = 0x02; /* US */
   info.version = 2;         /* revision 2 */
   info.db_match = 2;
   vp_set_game_info(&info);

   vp_game_info_t out;
   vp_get_game_info(&out);
   CHECK(out.flags & VP_GAME_FLAG_REVISION, "revision flag set");
   CHECK(strstr(out.id, "r2") != NULL, "id includes revision");
   CHECK(strstr(out.id, "US") != NULL, "id includes region");
}

/* ------------------------------------------------------------------ */
/* Tests: invalid input & robustness                                   */
/* ------------------------------------------------------------------ */

static void test_invalid_viewport_data(void)
{
   vp_reset();
   setup_game("Invalid Input Game", 0xAAAAAAAA, 0xBBBBBBBB, 0);

   /* Degenerate / invalid rects must not crash and must not produce a
    * split-screen result. */
   vp_rect_t bad[4] = {
      RECT(0,    0,    0,      0),      /* zero size   */
      RECT(-10,  -10,  100,    100),    /* negative origin (valid size) */
      RECT(100,  100,  -50,    -50),    /* negative size (invalid) */
      RECT(0,    0,    100000, 100000)  /* absurdly large */
   };
   uint64_t frame = 0;
   feed_n(bad, 4, 20, 1, 1, 1, false, &frame);

   vp_detection_result_t r;
   vp_get_result(&r);
   /* Must not be a confirmed split-screen from garbage input. */
   CHECK(!r.isolation_safe, "invalid data must not be isolation-safe");
   CHECK(r.layout != VP_LAYOUT_QUAD_4P, "invalid data must not yield QUAD_4P");
}

static void test_zero_output_dimensions(void)
{
   /* Unknown output dimensions (0x0) must be handled without crashing. */
   vp_reset();
   setup_game("No VI Info Game", 0x12121212, 0x34343434, 0);

   vp_frame_input_t in;
   memset(&in, 0, sizeof(in));
   in.rect_count = 2;
   in.rects[0] = (vp_rect_t){0, 0, 320, 120};
   in.rects[1] = (vp_rect_t){0, 120, 320, 120};
   in.out_width = 0;
   in.out_height = 0;
   in.dlist_count = 2;
   for (int i = 0; i < 20; ++i) { in.frame = (uint64_t)i + 1; vp_process_frame(&in); }

   vp_detection_result_t r;
   vp_get_result(&r);
   CHECK(!r.isolation_safe || r.layout == VP_LAYOUT_HORIZONTAL_2P,
         "zero-dimension input handled safely");
}

/* ------------------------------------------------------------------ */
/* Tests: confidence & fallback                                        */
/* ------------------------------------------------------------------ */

static void test_confidence_and_fallback(void)
{
   /* A single 2P-like frame (no temporal stability) must NOT be confirmed. */
   vp_reset();
   setup_game("Flicker Game", 0xAAAAAAAA, 0xBBBBBBBB, 0);

   vp_rect_t rects[2] = {
      RECT(0, 0, OUT_W, OUT_H / 2),
      RECT(0, OUT_H / 2, OUT_W, OUT_H / 2)
   };
   /* Feed only a few frames - below the stability minimum. */
   uint64_t frame = 0;
   feed_n(rects, 2, 5, 2, 1, 2, true, &frame);

   vp_detection_result_t r;
   vp_get_result(&r);
   CHECK(r.status != VP_STATUS_CONFIRMED,
         "few frames must not reach CONFIRMED");
   CHECK(!r.isolation_safe, "unconfirmed layout must not be isolation-safe");

   /* Now stabilize and confirm it becomes safe. */
   feed_n(rects, 2, 40, 2, 1, 2, true, &frame);
   vp_get_result(&r);
   CHECK_EQ_INT(r.status, VP_STATUS_CONFIRMED, "stable layout => CONFIRMED");
   CHECK(r.isolation_safe, "confirmed layout => isolation-safe");
   CHECK(r.confidence >= 0.75f, "confidence meets confirmed threshold");
}

static void test_fallback_on_layout_change(void)
{
   /* When a confirmed 2P game suddenly renders a single full-screen frame
    * (e.g. a cutscene), detection must not keep forcing a split without
    * evidence; after enough inconsistent frames it falls back. */
   vp_reset();
   setup_game("Changing Game", 0x12121212, 0x34343434, 0);

   int hh = OUT_H / 2;
   vp_rect_t two[2] = { RECT(0, 0, OUT_W, hh), RECT(0, hh, OUT_W, hh) };
   vp_rect_t full[1] = { RECT(0, 0, OUT_W, OUT_H) };

   uint64_t frame = 0;
   feed_n(two, 2, 40, 2, 1, 2, true, &frame);
   vp_detection_result_t r;
   vp_get_result(&r);
   CHECK_EQ_INT(r.layout, VP_LAYOUT_HORIZONTAL_2P, "initially 2P");

   /* Feed a long run of full-screen frames to push 2P out of the window. */
   feed_n(full, 1, 80, 1, 1, 1, false, &frame);
   vp_get_result(&r);
   CHECK(r.layout != VP_LAYOUT_HORIZONTAL_2P || !r.isolation_safe,
         "after sustained full-screen, no longer forced 2P isolation");
}

static void test_repeated_detection_stability(void)
{
   /* Feeding the same layout repeatedly must produce a stable, non-oscillating
    * result. */
   vp_reset();
   setup_game("Stable Game", 0x11111111, 0x22222222, 2);

   vp_rect_t rects[2] = {
      RECT(0,       0, OUT_W / 2, OUT_H),
      RECT(OUT_W / 2, 0, OUT_W / 2, OUT_H)
   };
   uint64_t frame = 0;
   feed_n(rects, 2, 120, 2, 1, 2, true, &frame);

   vp_detection_result_t first;
   vp_get_result(&first);

   int confirmed_count = 0;
   for (int i = 0; i < 50; ++i)
   {
      feed_frame(rects, 2, 2, 1, 2, true, frame++);
      vp_detection_result_t r;
      vp_get_result(&r);
      if (r.layout == VP_LAYOUT_VERTICAL_2P && r.status == VP_STATUS_CONFIRMED)
         confirmed_count++;
      CHECK(r.layout == first.layout, "layout does not oscillate");
   }
   CHECK_EQ_INT(confirmed_count, 50, "consistently confirmed across frames");
}

static void test_disabled_detection(void)
{
   vp_reset();
   vp_set_enabled(false);
   setup_game("Disabled Game", 0xAAAAAAAA, 0xBBBBBBBB, 0);

   vp_rect_t rects[2] = {
      RECT(0, 0, OUT_W, OUT_H / 2),
      RECT(0, OUT_H / 2, OUT_W, OUT_H / 2)
   };
   uint64_t frame = 0;
   feed_n(rects, 2, 40, 2, 1, 2, true, &frame);

   vp_detection_result_t r;
   vp_get_result(&r);
   CHECK(!r.isolation_safe, "disabled detection never isolation-safe");
   CHECK_EQ_INT(r.layout, VP_LAYOUT_UNKNOWN, "disabled detection => UNKNOWN");

   vp_set_enabled(true);
   CHECK(vp_is_enabled(), "re-enabled");
}

/* ------------------------------------------------------------------ */
/* Tests: profiles                                                     */
/* ------------------------------------------------------------------ */

static void test_profile_mapping_override(void)
{
   vp_reset();
   /* Register a verified profile that maps P1 to the BOTTOM viewport
    * (unconventional), for a game identified by CRC. */
   vp_profile_t prof;
   memset(&prof, 0, sizeof(prof));
   prof.crc1 = 0xCAFEBABE;
   prof.crc2 = 0xDEADBEEF;
   prof.layout = VP_LAYOUT_HORIZONTAL_2P;
   prof.viewport_count = 2;
   /* Unmapped players must use VP_PLAYER_UNKNOWN (0 is a valid viewport). */
   for (int i = 0; i < 4; ++i)
      prof.player_to_viewport[i] = VP_PLAYER_UNKNOWN;
   prof.player_to_viewport[0] = 1; /* P1 -> viewport index 1 */
   prof.player_to_viewport[1] = 0; /* P2 -> viewport index 0 */
   prof.status = VP_PROFILE_VERIFIED;
   prof.force_layout = false;
   vp_profile_register(&prof);

   vp_game_info_t info;
   memset(&info, 0, sizeof(info));
   snprintf(info.goodname, sizeof(info.goodname), "Unconventional Split");
   info.crc1 = 0xCAFEBABE;
   info.crc2 = 0xDEADBEEF;
   info.db_match = 2;
   vp_set_game_info(&info);

   const vp_profile_t *found = vp_profile_find(&info);
   CHECK(found != NULL, "profile found by CRC");

   int hh = OUT_H / 2;
   vp_rect_t rects[2] = { RECT(0, 0, OUT_W, hh), RECT(0, hh, OUT_W, hh) };
   uint64_t frame = 0;
   feed_n(rects, 2, 40, 2, 1, 2, true, &frame);

   vp_detection_result_t r;
   vp_get_result(&r);
   CHECK_EQ_INT(r.layout, VP_LAYOUT_HORIZONTAL_2P, "layout detected");
   CHECK(r.evidence & VP_EV_PROFILE_MATCH, "profile match evidence");
   /* Verified profile mapping overrides the spatial default. */
   CHECK_EQ_INT(r.player_to_viewport[0], 1, "profile maps P1 -> vp1");
   CHECK_EQ_INT(r.player_to_viewport[1], 0, "profile maps P2 -> vp0");
}

/* --- profile validation system (status / revision pins / MD5-only rule) --- */

static void test_profile_status_helper(void)
{
   CHECK(!vp_profile_is_verified(NULL), "NULL => not verified");
   vp_profile_t p;
   memset(&p, 0, sizeof(p));
   CHECK(!vp_profile_is_verified(&p), "zero-init (DETECTED) => not verified");
   p.status = (uint8_t)VP_PROFILE_CANDIDATE;
   CHECK(!vp_profile_is_verified(&p), "CANDIDATE => not verified");
   p.status = (uint8_t)VP_PROFILE_VERIFIED;
   CHECK(vp_profile_is_verified(&p), "VERIFIED => verified");
   p.status = (uint8_t)VP_PROFILE_UNSUPPORTED;
   CHECK(!vp_profile_is_verified(&p), "UNSUPPORTED => not verified");
   p.status = (uint8_t)VP_PROFILE_INVALIDATED;
   CHECK(!vp_profile_is_verified(&p), "INVALIDATED => not verified");
}

static void test_profile_revision_and_country_pin(void)
{
   vp_reset();
   vp_profile_t prof;
   memset(&prof, 0, sizeof(prof));
   prof.crc1 = 0xAAAA0001u;
   prof.crc2 = 0xBBBB0002u;
   prof.layout = VP_LAYOUT_HORIZONTAL_2P;
   prof.viewport_count = 2;
   for (int i = 0; i < 4; ++i)
      prof.player_to_viewport[i] = VP_PLAYER_UNKNOWN;
   prof.player_to_viewport[0] = 0;
   prof.status = (uint8_t)VP_PROFILE_VERIFIED;
   prof.profile_version = 1;
   prof.version_match = 1;
   prof.version = 2;      /* requires exactly revision 2 */
   prof.country_match = 1;
   prof.country = 0x45;   /* requires country code 0x45 */
   vp_profile_register(&prof);

   vp_game_info_t info;
   memset(&info, 0, sizeof(info));
   info.crc1 = 0xAAAA0001u;
   info.crc2 = 0xBBBB0002u;
   info.db_match = 1;
   info.flags = 0;
   info.version = 1;
   info.country_code = 0x45;
   CHECK(vp_profile_find(&info) == NULL, "wrong revision => no match");

   info.version = 2;
   CHECK(vp_profile_find(&info) != NULL, "exact revision => match");

   info.country_code = 0x44;
   CHECK(vp_profile_find(&info) == NULL, "wrong country => no match");

   info.country_code = 0x45;
   CHECK(vp_profile_find(&info) != NULL, "exact revision+country => match");
}

static void test_profile_modified_rom_md5_only(void)
{
   vp_reset();
   /* CRC-only profile (retail identification) */
   vp_profile_t crc_prof;
   memset(&crc_prof, 0, sizeof(crc_prof));
   crc_prof.crc1 = 0xCCCC0001u;
   crc_prof.crc2 = 0xDDDD0002u;
   crc_prof.layout = VP_LAYOUT_VERTICAL_2P;
   crc_prof.viewport_count = 2;
   for (int i = 0; i < 4; ++i)
      crc_prof.player_to_viewport[i] = VP_PLAYER_UNKNOWN;
   crc_prof.player_to_viewport[0] = 0;
   crc_prof.status = (uint8_t)VP_PROFILE_VERIFIED;
   vp_profile_register(&crc_prof);

   /* MD5-pinned profile for the same game */
   vp_profile_t md5_prof;
   memset(&md5_prof, 0, sizeof(md5_prof));
   snprintf(md5_prof.md5, sizeof(md5_prof.md5), "%s",
            "abcd1234abcd1234abcd1234abcd");
   md5_prof.layout = VP_LAYOUT_VERTICAL_2P;
   md5_prof.viewport_count = 2;
   for (int i = 0; i < 4; ++i)
      md5_prof.player_to_viewport[i] = VP_PLAYER_UNKNOWN;
   md5_prof.status = (uint8_t)VP_PROFILE_VERIFIED;
   vp_profile_register(&md5_prof);

   vp_game_info_t info;
   memset(&info, 0, sizeof(info));
   info.crc1 = 0xCCCC0001u;
   info.crc2 = 0xDDDD0002u;
   info.db_match = 2;
   info.flags = 0;
   snprintf(info.md5, sizeof(info.md5), "%s", "ffff0000ffff0000ffff0000ffff0000");

   /* Retail ROM: the CRC-only profile matches. */
   const vp_profile_t *f1 = vp_profile_find(&info);
   CHECK(f1 != NULL && f1->md5[0] == '\0', "retail ROM: CRC profile matches");

   /* MODIFIED ROM (header CRC matches, content differs): CRC-only must be
    * rejected; with a non-matching MD5 nothing matches. */
   info.flags = VP_GAME_FLAG_MODIFIED;
   CHECK(vp_profile_find(&info) == NULL,
         "modified ROM: CRC-only profile rejected, MD5 mismatch => none");

   /* MODIFIED ROM whose full MD5 exactly matches the pinned profile: only
    * then is the profile accepted. */
   snprintf(info.md5, sizeof(info.md5), "%s", "abcd1234abcd1234abcd1234abcd");
   const vp_profile_t *f3 = vp_profile_find(&info);
   CHECK(f3 != NULL && f3->md5[0] != '\0',
         "modified ROM with exact MD5 => MD5-pinned profile matches");

   /* HOMEBREW flag obeys the same rule. */
   info.flags = VP_GAME_FLAG_HOMEBREW;
   snprintf(info.md5, sizeof(info.md5), "%s", "ffff0000ffff0000ffff0000ffff0000");
   CHECK(vp_profile_find(&info) == NULL, "homebrew ROM: CRC-only rejected");
}

/* --- §4: ROM change / core reset must clear the renderer target --------- */

static void test_vp_reset_clears_isolation_target(void)
{
   vp_isolation_target_t t, out;
   memset(&t, 0, sizeof(t));
   t.active = true;
   t.generation = 7;
   t.session_id = 0xABCDu;
   t.x = 0; t.y = 0; t.width = 320; t.height = 240;
   t.vi_width = 640; t.vi_height = 480;
   CHECK(vpi_publish(&t), "target published");
   CHECK(vpi_get_target(&out) && out.active, "target active");

   vp_reset(); /* the ROM-load / core-reset path in the core */

   CHECK(!vpi_get_target(&out), "vp_reset clears the isolation target");
   CHECK(out.active == false, "cleared target reports inactive");

   /* after the clear, the generation baseline is fresh: the same target can
    * be republished for the NEW game/session (no permanent lockout) */
   CHECK(vpi_publish(&t), "republish after reset accepted (baseline reset)");
   vpi_clear();
}

/* ------------------------------------------------------------------ */
/* Main                                                                */
/* ------------------------------------------------------------------ */

int main(void)
{
   printf("=== mupen64plus-next viewport detection unit tests ===\n");
   vp_init();

   RUN_TEST(test_no_split_screen);
   RUN_TEST(test_horizontal_2p);
   RUN_TEST(test_vertical_2p);
   RUN_TEST(test_quad_4p);
   RUN_TEST(test_three_player);
   RUN_TEST(test_dynamic_layout);
   RUN_TEST(test_menu_hud_false_positives);
   RUN_TEST(test_hud_panel_over_viewport);
   RUN_TEST(test_fullscreen_clear_plus_split);
   RUN_TEST(test_unknown_game);
   RUN_TEST(test_modified_rom_identifier);
   RUN_TEST(test_homebrew_identifier);
   RUN_TEST(test_revision_identifier);
   RUN_TEST(test_invalid_viewport_data);
   RUN_TEST(test_zero_output_dimensions);
   RUN_TEST(test_confidence_and_fallback);
   RUN_TEST(test_fallback_on_layout_change);
   RUN_TEST(test_repeated_detection_stability);
   RUN_TEST(test_disabled_detection);
   RUN_TEST(test_profile_mapping_override);
   RUN_TEST(test_profile_status_helper);
   RUN_TEST(test_profile_revision_and_country_pin);
   RUN_TEST(test_profile_modified_rom_md5_only);
   RUN_TEST(test_vp_reset_clears_isolation_target);

   printf("\n=== %d checks run, %d failed ===\n", g_tests_run, g_tests_failed);
   if (g_tests_failed == 0)
      printf("ALL TESTS PASSED\n");
   else
      printf("TESTS FAILED\n");
   return g_tests_failed == 0 ? 0 : 1;
}
