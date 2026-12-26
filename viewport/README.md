# N64 Game Identification & Split-Screen / Viewport Detection

This directory implements a reliable **game identification** and
**split-screen / viewport detection** subsystem for Mupen64Plus-Next, plus the
GLideN64 integration that feeds it and the libretro core hooks that expose it.

The design goal, stated plainly:

> **If no split-screen is detected, or detection confidence is insufficient,
> the original rendering behavior is preserved completely.** A split-screen
> layout is never forced onto a game that does not use one.

---

## 1. Module layout

| File | Role |
|------|------|
| `viewport.h` | Public C API: types, classification enums, frame input, result, profiles. |
| `viewport_internal.h` | Internal state + tunables + helper prototypes. |
| `viewport_id.c` | Game identification: stable id, region/revision, retail / modified / homebrew flags. |
| `viewport_profiles.c` | Per-game profile database + lookup (MD5 / CRC / cartridge-id). |
| `viewport_detect.c` | Detection core: rect filtering, classification, temporal stability, confidence, status, player mapping, per-frame orchestration. |
| `viewport_api.c` | Public API implementation: lifecycle, game info, result getters, names. |
| `tests/test_viewport.c` | Standalone unit tests (no emulator / GPU required). |
| `tests/Makefile` | Builds and runs the unit tests with any C11 compiler. |

The subsystem is **pure logic**: it depends only on the C standard library. It
is compiled into the libretro core (`Makefile.common`) and can also be built
and tested completely standalone.

### Integration points

* **GLideN64** (`GLideN64/src/ViewportDetector.{h,cpp}`) aggregates per-frame
  graphics-pipeline signals and calls `vp_process_frame()` once per output
  frame. Hooks were added to:
  * `gDP.cpp` → `gDPSetScissor()` (scissor rects), `gDPSetColorImage()`
    (framebuffer targets)
  * `RSP.cpp` → `RSP_ProcessDList()` (display-list count)
  * `gSP.cpp` → `gSPViewport()` (explicit 3D viewport), `gSPMatrix()`
    (projection loads)
  * `VI.cpp` → `VI_UpdateScreen()` (end-of-frame aggregation)
  * `common/CommonAPIImpl_common.cpp` → `PluginAPI::RomOpen()` (accumulator
    reset on ROM open)
* **libretro core** (`libretro/libretro.c`) binds the ROM identity on load /
  reset, handles the `viewport-detection` core option, and logs result
  transitions.
* **mupen64plus-core** (`src/main/rom.c`, `rom.h`) records *how* the ROM matched
  the game database (`g_rom_db_match`), enabling modified-ROM detection.

---

## 2. Game identification

Identifiers used (in order of stability):

1. **Full-ROM MD5** (`ROM_SETTINGS.MD5`) — unique per ROM image. Strongest key.
2. **Header CRC1 / CRC2** (`ROM_HEADER.CRC1/CRC2`, host order via `tohl`).
3. **Internal name** (`ROM_HEADER.Name`) and database **good name**.
4. **Region** (`Country_code`) and **revision** (`Version`).
5. **Cartridge ID** (game serial).

`vp_set_game_info()` derives a stable `vp_game_info_t::id` and flags:

* `VP_GAME_FLAG_UNKNOWN_DB` — not present in the game database.
* `VP_GAME_FLAG_MODIFIED` — the header CRC matches a known game but the
  full-ROM MD5 does **not** (i.e. a modified ROM / ROM hack / bad dump). This
  relies on `g_rom_db_match` from `rom.c`: `1` = CRC-only match, `2` = MD5
  match, `0` = no match.
* `VP_GAME_FLAG_HOMEBREW` — advanced homebrew header (`Cartridge_ID == 0x4445`).
* `VP_GAME_FLAG_REVISION` — a specific revision is recorded.

Unknown ROMs need no predefined profile: **automatic detection is the default
for every game.**

---

## 3. Classification

`vp_layout_t` categories:

| Value | Meaning |
|-------|---------|
| `NONE` | No split-screen: single full-screen viewport. |
| `HORIZONTAL_2P` | Two viewports stacked vertically (top/bottom). |
| `VERTICAL_2P` | Two viewports arranged horizontally (left/right). |
| `QUAD_4P` | Four independent viewport regions (2×2 grid). |
| `THREE_PLAYER` | Three active viewports. |
| `DYNAMIC` | Layout changes during gameplay. |
| `CUSTOM` | Non-standard viewport arrangement. |
| `UNKNOWN` | Insufficient evidence. |

The classifier does **not** assume rectangular layouts: two large rects that
are neither cleanly stacked nor side-by-side become `CUSTOM`; four rects that
do not form a clean 2×2 grid become `CUSTOM`.

---

## 4. Detection methodology (multi-signal correlation)

A single heuristic is never trusted. Each output frame is summarized by the
video plugin and classified from **correlated** signals:

### Primary signal — scissor tiling
Distinct RDP scissor rectangles observed during the frame, after:
* **area filtering** (rects below `VP_MIN_VIEWPORT_AREA_FRACTION` = 10% of the
  output are dropped — removes minimaps, status bars, small HUDs),
* **deduplication** (near-identical / high-IOU rects collapse),
* **overlay suppression** (a partial rect mostly contained in a *larger partial*
  rect is treated as a HUD/overlay drawn over a viewport and dropped),
* **full-screen separation** (rects ≥ 85% coverage are background/clear, never
  counted as a player viewport — this prevents a full-screen clear from being
  mistaken for a third viewport).

2–4 surviving large, non-overlapping rects ⇒ `VP_EV_SCISSOR_TILING`.

### Corroborating signals
* `VP_EV_GRID_ALIGNED` — rects form an aligned, near-equal grid.
* `VP_EV_TEMPORAL_STABILITY` — the same layout dominates a 90-frame window
  (≥ 60% agreement, ≥ 12 consecutive frames).
* `VP_EV_MULTI_DL` — display-list count corroborates the viewport count.
* `VP_EV_GSP_VIEWPORT` — the game explicitly set a 3D viewport (`gSPViewport`).
* `VP_EV_COLOR_IMAGE_SPLIT` — multiple framebuffer targets.
* `VP_EV_PROJECTION_SPLIT` — multiple distinct projection matrices (per-player
  cameras).
* `VP_EV_PROFILE_MATCH` — a per-game profile exists for this game.

### Runtime changes
The temporal-stability window lets games switch between full-screen, 2P, 4P,
menus and loading screens. If several split-screen classes appear frequently
(≥ 15% each), the layout is classified `DYNAMIC`. When evidence for a
previously confirmed layout decays, the status drops and rendering falls back
to original automatically.

---

## 5. Confidence, status and safe fallback

`vp_detection_result_t` carries: game identity, layout, status, viewport count,
viewport rects, player→viewport mapping, confidence (0..1), evidence bitmask,
last-update frame, frame counter and `isolation_safe`.

Operational states:

* **`CONFIRMED`** — sufficient evidence; `isolation_safe` may be true.
* **`PROVISIONAL`** — potential split-screen; more observations needed;
  `isolation_safe` is false.
* **`UNKNOWN`** — insufficient evidence; rendering is never altered.

Confidence is the weighted sum of the evidence signals (see
`viewport_internal.h`). `isolation_safe` is true **only** when the status is
`CONFIRMED`, the layout is a real split-screen (2/3/4/3-player), and there are
≥ 2 viewports. `NONE`, `DYNAMIC`, `CUSTOM` and `UNKNOWN` are **never**
isolation-safe. A frontend / renderer should gate any viewport isolation on
`vp_isolation_safe()`.

---

## 6. Per-game profiles

`vp_profile_t` encodes verified (or explicitly theoretical) knowledge:

* Match keys: MD5 (exact), CRC1/CRC2, cartridge id (wildcards supported).
* Expected layout, viewport count, rects and a reliable player→viewport
  mapping.
* `verified` — empirically confirmed (vs theoretical).
* `force_layout` — an explicit compatibility override.

Rules enforced by the detector:

* **Automatic detection is the default.** The built-in profile table is empty;
  profiles are added only after verification (see `COMPATIBILITY.md`).
* A non-forcing profile only **adds confidence** and provides the player
  mapping; it never overrides runtime evidence.
* `force_layout` overrides detection **only** when the profile is `verified`
  (an explicit compatibility rule).
* `player_to_viewport` uses `VP_PLAYER_UNKNOWN` for unmapped players; note that
  `0` is a valid viewport index, so unmapped entries must be set explicitly.

Profiles can be registered at runtime via `vp_profile_register()` (e.g. from a
future user compatibility file).

---

## 7. Independent player display (netplay integration)

The result exposes each viewport's rect (in VI output pixels) plus the
player→viewport mapping, so each device in a local netplay session can show
one player's viewport full-screen:

* Phone A (host, slot 0) renders **viewport P1**.
* Phone B (client, slot 1) renders **viewport P2**.

The netplay integration lives in `netplay/netplay_viewport.c` (see
`netplay/README.md` §7): `npv_evaluate()` combines the detection result,
the netplay session state, the **verified** game profile and an explicit
experimental opt-in (`netplay.conf: viewport_render=on`, default OFF) into
one gated decision:

* any gate failing ⇒ **original full-screen rendering is kept** (the
  default for every game today),
* all gates passing ⇒ `npv_target_t` carries the local player's viewport
  rect (live detection geometry at the profile-verified index).

Hard rules enforced (and unit-tested, `tests/test_netplay_viewport.c`):

* Spatial ordering is **never** proof of player identity — a *verified*
  profile mapping is required (theoretical profiles never enable rendering).
* `isolation_safe` alone is **not** proof that renderer isolation would
  succeed; detection confidence and verified rendering capability are
  separate gates (G3 + G4).
* A profile never overrides reliable runtime evidence: if the live layout
  differs from the profile's expected layout (menu, cutscene, mode switch),
  the device falls back to full screen (G5).
* `DYNAMIC` / `CUSTOM` / `UNKNOWN` / `PROVISIONAL` never qualify.

The query interface for renderers/frontends is `npgl_get_viewport_target()`
(`libretro/netplay_glue.h`).

**Renderer-side presentation is deliberately not enabled in v1**: per the
project rules, no game may be advertised as supported until its viewport
mapping AND full-screen rendering were validated on real hardware. The
implementation guidance for that future step (isolate at the
framebuffer→window presentation transform, preserving projection/scissor/
depth state and per-player HUD; never crop a final screenshot blindly;
never alter the default path) is documented there and in
`viewport/COMPATIBILITY.md`.

---

## 8. Performance

* No pixel analysis; only graphics-pipeline metadata already computed.
* Per frame: O(rects) filtering/classification (rects ≤ `VP_MAX_INPUT_RECTS`)
  and O(1) temporal tracking. No heap allocation in the hot path.
* Stable profiles are cached; the profile match is recomputed only when the
  game identity changes.
* Detection adds a bounded number of integer/float operations per RDP scissor
  change and one aggregation per frame; it does not modify emulation timing or
  RSP/RDP accuracy.
* When the `viewport-detection` core option is disabled, `vp_process_frame()`
  returns immediately and the GLideN64 adapter skips aggregation.

---

## 9. Threading contract

* `vp_process_frame()` and the GLideN64 `observe*()` hooks run on the
  RSP / plugin command thread (the thread that executes `RDP_ProcessRDPList`
  and `VI_UpdateScreen`).
* `vp_get_result()` / `vp_isolation_safe()` may be called from the frontend
  thread; the result is a small fixed-size snapshot. Torn reads of individual
  fields are benign for informational use; `isolation_safe` is a single boolean.
  A seqlock can be added later if strict consistency is required.
* The module keeps no internal locks to avoid synchronization stalls on the hot
  path.

---

## 10. Limitations

* **Coordinate normalization**: scissor rects are reported in native RDP units
  and normalized by mapping their union bounding box onto the VI output
  rectangle. For tile-style split-screen games (the common case) this is
  accurate; for heavily letterboxed layouts the absolute rects are approximate
  (relative geometry — what classification needs — is preserved).
* **Video plugin coverage**: the runtime hooks are implemented for **GLideN64**
  (the default plugin). The `viewport/` feed API is plugin-agnostic, so
  ParaLLEl-RDP and Angrylion can be integrated later without changing the
  subsystem. Until then those plugins produce no observations (⇒ `UNKNOWN`,
  i.e. original rendering — the safe default).
* **Player mapping** for 3P/4P without a verified profile is a spatial
  heuristic (top-left → P1, etc.); verified profiles override it.
* See `COMPATIBILITY.md` for the verified-vs-theoretical support matrix.

---

## 11. Building & testing the subsystem standalone

```sh
cd viewport/tests
make        # builds and runs the unit tests
make clean
```

The tests require only a C11 compiler; no emulator, video plugin or GPU.