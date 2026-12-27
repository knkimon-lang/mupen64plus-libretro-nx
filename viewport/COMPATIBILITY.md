# Split-Screen / Viewport Detection — Compatibility Matrix

This matrix documents **verified** results separately from **theoretical**
support, as required. No copyrighted ROMs are committed; verification uses
legally obtained game images only.

> **Status legend (detection + profiles)**
> * ✅ **VERIFIED** — empirically confirmed on real hardware / accurate
>   emulation, with the detection log matching the on-screen layout AND the
>   player→view mapping demonstrated per §1 runbook. The ONLY profile status
>   that may enable per-player isolation.
> * 🟡 **CANDIDATE** — the game is publicly known to use split-screen and/or
>   the runtime identity correlator has produced a behavioural candidate
>   mapping, but the mapping has **not** been confirmed on real hardware.
>   Never enables isolation.
> * 🔵 **DETECTED** — automatic runtime detection suggests a layout for this
>   game; no human evidence. Never enables isolation.
> * ⛔ **UNSUPPORTED** — explicitly determined unable to isolate safely.
> * 🚫 **INVALIDATED** — previously VERIFIED but evidence is now stale or
>   contradicted (layout changed, different revision/ROM); must be
>   re-validated. Never enables isolation.
>
> No profile becomes VERIFIED merely because unit tests pass. Validation is a
> real-hardware / real-game act recorded below.

---

## 1. Verified games

**Currently none.** The exact verification blocker: **no physical Android
devices and no game ROMs are available in the development environment used
for this repository.** Everything automated (detection logic, identity
correlation, decision gates, geometry, build) is unit-tested and CI-verified;
the per-player *presentation* remains NOT-YET-VERIFIED until §1's runbook is
executed on real hardware with a real game.

### 1.1 Verification runbook (per game, per mode)

Prerequisites: two Android devices on one hotspot, the same legally obtained
ROM + the same core build on both, `netplay-mode` Host/Client, Threaded
Renderer OFF, `viewport_render=on` in `netplay.conf` (experimental opt-in).

1. **Identity capture**: launch the game; record from the log: game name,
   CRC1/CRC2, MD5 (`[viewport]`/netplay compat lines), region/version, and
   the exact game mode used (2P race, 4P battle, …).
2. **Detection confirmation**: enter each multiplayer mode (1P / 2P / 3P / 4P,
   menus, loading screens, mid-race). Observe `[viewport]` lines:
   `layout=... status=... vps=N conf=... safe=...`. `status=CONFIRMED` /
   `safe=yes` must appear ONLY during genuine split-screen gameplay.
3. **Behavioural identity evidence**: have player 1 steer/move only; the log
   must show the identity correlator producing a CANDIDATE mapping for slot 0
   (and then repeat with player 2 only, slot 1). Record which screen region
   reacts to which controller. This is the evidence that ties a *view* to a
   *logical player slot* — never positional guessing.
4. **Visual confirmation**: with `viewport_render=on` and a REGISTERED
   profile (step 5), each device must show its own assigned view full-screen,
   correct HUD, correct aspect, no other player's view, no stretch/crop
   artefacts. Verify during movement, item use, menu/race transitions and
   player-position changes (camera states).
5. **Profile registration**: only after steps 1–4 pass, register a
   `vp_profile_t` with `status = VP_PROFILE_VERIFIED`, exact ROM identity
   (MD5 strongly preferred; CRC + `version_match`/`country_match` pins for
   retail revisions), `profile_version`, `player_count`, `mode`, mapping,
   coord-space/HUD/aspect/dynamic descriptions and evidence notes (see §5).
6. **Record the result** in the Verified table (§1.2) with date, hardware,
   build commit and all observed values.

A CRC-only match is NOT sufficient for a modified/hacked ROM or an
unrecorded revision: MODIFIED/HOMEBREW games match profiles only by exact
full-ROM MD5 (enforced in `vp_profiles_find`).

### 1.2 Verified table

| Game | Region/Rev | CRC1:CRC2 | MD5 | Mode | Layout | Viewports | Player mapping | Status |
|------|-----------|-----------|-----|------|--------|-----------|----------------|--------|
| _none yet_ | | | | | | | | |

---

## 2. Candidate games (detection expected; mapping UNVERIFIED)

These titles are publicly documented as using native split-screen. The
**automatic** detector is expected to handle them without a profile; the
exact orientation/mapping is **unverified** and must never be relied upon for
isolation. Runtime identity correlation (below) may produce CANDIDATE
mappings during testing — candidates are advisory only and never enable
isolation by themselves.

| Game | Players | Expected layout (UNVERIFIED) | Notes |
|------|---------|------------------------------|-------|
| Mario Kart 64 | 2–4 | 2P split; 3P/4P multi-quadrant | Primary isolation candidate — see §6 runbook. |
| GoldenEye 007 | 2–4 | 2P split; 4P quadrants | Confirm orientation + player order. |
| Cruis'n USA / Cruis'n World | 2–4 | racing split | Confirm orientation. |
| F-Zero X | 2 | 2P split | Confirm orientation. |
| Wave Race 64 | 2 | 2P split | Confirm orientation. |
| San Francisco Rush | 2 | 2P split | Confirm orientation. |
| Mario Party 1–3 | 2–4 | shared / split variants | May be `CUSTOM`/`DYNAMIC`; verify. |
| Pokémon Stadium 1–2 | 2 | battle split | Verify whether viewports are separable. |

> Entries are intentionally **not** marked verified. Orientation conventions
> (top/bottom vs left/right, and which viewport is P1) vary per title and must
> be confirmed empirically before promotion to the Verified table or a
> VERIFIED profile.

---

## 3. Player-identity evidence model (how a view is tied to a slot)

Position is NOT identity. The subsystem distinguishes four things:

1. **Detected viewport** — a rendered region (detection signals: scissor
   tiling, temporal stability, grid alignment, colour-image count, display
   lists, projection splits).
2. **Independently rendered camera** — a view whose projection/model-view
   matrices are loaded per pass (GLideN64 `gSPMatrix` hooks hash each LOAD
   and attribute it to the view whose scissor is the active pass).
3. **Verified player-to-view mapping** — a VERIFIED profile mapping, or a
   CANDIDATE from behavioural correlation: when player P's input changes,
   the single view whose camera hash changes within a 3-frame window is
   attributed to P (ambiguity guard: 0 or ≥2 changed views = no evidence;
   camera motion without input never credits). Repeated unambiguous events
   (≥5) produce a CANDIDATE with bounded confidence. **Correlation never
   reports VERIFIED.**
4. **Safe renderer isolation** — the gated presentation hook, active only
   with a VERIFIED profile + opt-in + all decision gates + hook-time
   coordinate-alignment preconditions.

Forbidden as proof (enforced by design): rectangle position alone, framebuffer
alternation alone, HUD position alone, scissor rectangles alone, "top-left is
P1" assumptions, ROM CRC alone for a revision/hack, and a single projection
matrix difference.

Runtime evidence overrides static profiles: if the correlator holds a stable
CANDIDATE for the local slot whose view does not substantially overlap the
profile-mapped viewport, the decision gate G7 forces full screen
(`gate:runtime-identity-conflict`). A contested mapping never isolates.

---

## 4. Netplay per-player viewport rendering — status

The full pipeline is IMPLEMENTED and unit-tested, and DORMANT by design:

* **Decision layer** (`netplay_viewport.c`): 7 gates (opt-in, session,
  slot, VERIFIED profile, CONFIRMED split, layout match, valid mapping)
  plus G7 identity-conflict. 62 gate-matrix unit checks.
* **Identity correlation** (`viewport_identity.c`): behavioural
  player↔view evidence (63 unit checks).
* **Renderer bridge** (`netplay_glue.c` → `viewport_isolation.c`):
  self-describing targets (session/slot/view/profile-version/generation),
  stale-generation rejection, publish-or-clear every frame, cleared on
  session teardown and on `vp_reset()` (ROM change/reset) — a previous
  game's selection can never leak.
* **Presentation hook** (`GLideN64 FrameBufferList::renderBuffer`):
  aspect-preserving letterboxed source-rect expansion of the player's
  viewport out of the game's own composited framebuffer (NOT a screenshot
  crop: projection/depth/per-viewport HUD preserved), gated by
  `vpi_check_alignment()` at hook time (non-interlaced, no VI origin
  offsets, full-width scanout, matching VI reference width). Any doubt ⇒
  original full-screen. Inactive path is byte-identical. 87 geometry/
  alignment unit checks.

**Status: NOT-YET-VERIFIED end-to-end.** Blockers (exact):
1. No physical Android devices / no game ROMs in this environment ⇒ the
   §1 runbook cannot be executed here.
2. No VERIFIED profile exists ⇒ the hook never activates in the field.
3. Coordinate-space end-to-end alignment (VI↔texture↔window on real VI
   registers, HUD placement, overscan) is reasoned from source and
   unit-tested in isolation, but must be confirmed on real rendering before
   any profile is enabled.

Until then every game renders the **complete original screen** on every
device (split-screen games show the full split screen on each device; netplay
input synchronisation works identically).

---

## 5. Adding a VERIFIED profile (example — do NOT enable without §1 evidence)

```c
static const vp_profile_t mario_kart_64_2p = {
   .crc1 = 0xXXXXXXXX, .crc2 = 0xYYYYYYYY,   /* from the emulator log */
   .md5  = "exact-full-rom-md5",              /* strongly preferred key */
   .layout = VP_LAYOUT_HORIZONTAL_2P,         /* as verified on screen */
   .viewport_count = 2,
   .viewports = { {0,0,320,239}, {0,240,320,239} }, /* expected rects */
   .player_to_viewport = {0, 1, VP_PLAYER_UNKNOWN, VP_PLAYER_UNKNOWN},
   .force_layout = false,                     /* trust runtime evidence */
   .status = VP_PROFILE_VERIFIED,             /* ONLY this status isolates */
   .profile_version = 1,
   .player_count = 2,
   .mode = 1,                                 /* 1 = 2-player mode */
   .coord_space = VP_COORD_VI_PIXELS,
   .hud_behavior = VP_HUD_PER_PLAYER,         /* HUD inside each viewport */
   .aspect_behavior = VP_ASPECT_NATIVE,
   .dynamic_rules = VP_DYN_PLAYER_COUNT,      /* layout varies with player count */
   .version_match = 1, .version = 0,          /* pin the revision (0 = any) */
   .country_match = 0,
   .note = "Verified <date> on <device/hardware>; evidence: <log/runbook ref>."
};
vp_profile_register(&mario_kart_64_2p);
```

Remember: `player_to_viewport` entries that are not mapped must be
`VP_PLAYER_UNKNOWN` (0 is a valid viewport index). A different ROM revision
or hack must get its own MD5-pinned profile (or INVALIDATE the old one).

---

## 6. Mario Kart 64 — candidate runbook (initial isolation target)

MK64 is the designated FIRST candidate (task §6) — as a *candidate*, not an
assumed-supported game. Nothing here is verified; execute on real hardware:

1. Two devices, hotspot, same ROM/build. Record ROM identity (CRC/MD5/region/
   version) from the log — the profile keys come from HERE, never from memory
   or the internet.
2. Host = player 1, Client = player 2 (distinct slots).
3. 2-player mode: confirm detection reaches CONFIRMED with 2 viewports during
   the race (not menus/loading). Record the observed layout + rects.
4. Identity evidence: P1 steers only → observe which region's camera responds
   (correlator candidate in logs). Repeat for P2. Record both mappings.
   Do NOT assume top=P1 or left=P1 — the observed evidence decides.
5. 4-player mode (if available): confirm the actual quadrant arrangement and
   each player's mapping; do NOT assume a 2×2 grid ordering.
6. Dynamic behaviour: menus, race transitions, item cutsences, player
   position changes — confirm the detector's DYNAMIC/CONFIRMED transitions
   and that isolation (once enabled) never shows a stale view.
7. Only if 3–6 all confirm: register the VERIFIED profile (§5) with the
   recorded identity, then re-run the full visual validation (§1.1 step 4)
   and record everything in §1.2.

Expected failure modes to watch for: shared-HUD elements outside the viewports
(decide handling — do not blindly duplicate/crop), aspect mismatches
(letterboxing correctness), camera states where exactly one view changes for
reasons unrelated to input (correlator ambiguity guard should reject them).

---

## 7. Super Smash Bros. 64 — shared-screen NEGATIVE test

Smash Bros. is the designated shared-screen candidate. Expected behaviour on
every device, in every mode:

* Full original image; **no crop, no zoom, no isolation** (detection reports
  `NONE`/single viewport → gate G4 fails → full screen).
* Independent controller assignment still works over netplay.
* If the detector ever finds ambiguous regions (menus/HUD), the original
  full-screen path MUST be kept.

This is a mandatory regression: run it alongside any MK64 verification and
record the result (the same way) — a shared-screen game that ever gets
cropped is a critical defect.

---

## 8. Unsupported / known limitations

| Case | Behavior | Rationale |
|------|----------|-----------|
| Games with no split-screen | `NONE`, never isolated | Correct: single viewport. |
| Menus / HUDs / minimaps | Filtered (area + overlay suppression) | Prevents false positives. |
| Full-screen clear + split | Clear treated as background | Prevents false `THREE_PLAYER`. |
| `DYNAMIC` layouts | Never `isolation_safe` | Changing layout is unsafe to isolate. |
| `CUSTOM` layouts | Never `isolation_safe` | Non-standard arrangement. |
| Letterboxed split-screen | Approximate absolute rects | Union-bounds normalization; relative geometry preserved. |
| Interlaced output | Never isolated (hook declines) | Second-field path stays normal. |
| VI origin offsets / partial scanout / VI-width change | Hook declines (alignment preconditions) | Coordinate spaces not provably aligned ⇒ full screen. |
| ParaLLEl-RDP / Angrylion plugins | No observations ⇒ `UNKNOWN` | Runtime hooks implemented for GLideN64 only (the default). Safe fallback. |
| 3P/4P player order without a VERIFIED profile | Never used for isolation | Only VERIFIED profiles isolate; candidates are advisory. |
| Runtime identity evidence contradicting the profile | G7 ⇒ full screen | Runtime evidence wins; contested mappings never isolate. |
| Games that cannot safely isolate views | Marked UNSUPPORTED | Never produce incorrect per-player images. |

See `netplay/README.md` for the full netplay setup and validation workflow.
