# Split-Screen / Viewport Detection — Compatibility Matrix

This matrix documents **verified** results separately from **theoretical**
support, as required. No copyrighted ROMs are committed; verification uses
legally obtained game images only.

> **Status legend**
> * ✅ **VERIFIED** — empirically confirmed on real hardware / accurate
>   emulation, with the detection log matching the on-screen layout. Safe for
>   `isolation_safe` / future per-player display.
> * 🟡 **THEORETICAL** — the game is publicly known to use split-screen and the
>   automatic detector is *expected* to classify it, but the exact layout has
>   **not** been confirmed in this subsystem yet. Not used for isolation.
> * ⛔ **UNSUPPORTED / LIMITATION** — cannot be safely isolated (see notes).

---

## 1. Verified games

**Currently none.** Verification requires running each title and comparing the
detector log (`[viewport] ...` lines, see `libretro.c`) against the on-screen
layout. Until that is done for a specific title, it remains *theoretical*.

The verification procedure for a title is:

1. Launch the game with the `viewport-detection` core option enabled.
2. Enter each multiplayer mode (1P / 2P / 3P / 4P, menus, loading screens).
3. Observe the `[viewport]` log lines: `game=... layout=... status=... vps=N
   conf=... safe=...`.
4. Confirm that `layout`, `viewport_count` and the player→viewport mapping match
   the real on-screen arrangement, and that `status=CONFIRMED` / `safe=yes`
   only during genuine split-screen gameplay.
5. If a title needs a reliable player mapping or a compatibility override, add
   a **verified** `vp_profile_t` (see `viewport_profiles.c` and the example in
   its source) and re-test.
6. Record the result here with the game's CRC1/CRC2/MD5 and region.

| Game | Region | CRC1:CRC2 | Layout | Viewports | Player mapping | Status |
|------|--------|-----------|--------|-----------|----------------|--------|
| _none yet_ | | | | | | |

---

## 2. Theoretical support (automatic detection expected)

These titles are publicly documented as using native split-screen. The
**automatic** detector is expected to handle them without a profile; the exact
orientation/mapping is **unverified** and must not be relied upon for isolation
until confirmed via the procedure above.

| Game | Players | Expected layout (UNVERIFIED) | Notes |
|------|---------|------------------------------|-------|
| Mario Kart 64 | 2–4 | 2P split; 3P/4P multi-quadrant | Confirm orientation + player order. |
| GoldenEye 007 | 2–4 | 2P split; 4P quadrants | Confirm orientation + player order. |
| Cruis'n USA / Cruis'n World | 2–4 | racing split | Confirm orientation. |
| F-Zero X | 2 | 2P split | Confirm orientation. |
| Wave Race 64 | 2 | 2P split | Confirm orientation. |
| San Francisco Rush | 2 | 2P split | Confirm orientation. |
| Mario Party 1–3 | 2–4 | shared / split variants | May be `CUSTOM`/`DYNAMIC`; verify. |
| Pokémon Stadium 1–2 | 2 | battle split | Verify whether viewports are separable. |

> Entries are intentionally **not** marked verified. Orientation conventions
> (top/bottom vs left/right, and which viewport is P1) vary per title and must
> be confirmed empirically before promotion to the Verified table or a profile.

---

## 3. Unsupported / known limitations

| Case | Behavior | Rationale |
|------|----------|-----------|
| Games with no split-screen | `NONE`, never isolated | Correct: single viewport. |
| Menus / HUDs / minimaps | Filtered (area + overlay suppression) | Prevents false positives. |
| Full-screen clear + split | Clear treated as background | Prevents false `THREE_PLAYER`. |
| `DYNAMIC` layouts | Never `isolation_safe` | Changing layout is unsafe to isolate. |
| `CUSTOM` layouts | Never `isolation_safe` | Non-standard arrangement. |
| Letterboxed split-screen | Approximate absolute rects | Union-bounds normalization; relative geometry preserved. |
| ParaLLEl-RDP / Angrylion plugins | No observations ⇒ `UNKNOWN` | Runtime hooks implemented for GLideN64 only (the default). Safe fallback. |
| 3P/4P player order without a profile | Spatial heuristic | Verified profiles override. |
| Games that cannot safely isolate views | Marked unsupported | Never produce incorrect per-player images. |

---

## 4. Netplay per-player viewport rendering — status

The netplay integration (`netplay/netplay_viewport.c`, gated decision
layer) is implemented and unit-tested (37 gate-matrix checks), but:

* **No game is enabled for per-player viewport rendering.** The feature
  requires ALL of: explicit `viewport_render=on` opt-in, an active netplay
  session, a *verified* profile mapping for the local slot, CONFIRMED
  split-screen detection matching the profile layout, and (for the actual
  presentation step) real-game validation of full-screen viewport rendering.
* Until a game passes that validation it renders the **complete original
  screen** on every device (split-screen games show the full split screen
  on each device; netplay input synchronization works identically).
* Validation procedure per game: run a 2-device session over hotspot →
  record game identity/hash/detected layout/mapping/sync behavior/latency/
  desync events/fallback usage → only then mark the game ✅ and register a
  verified profile with `force_layout=false`.

See `netplay/README.md` for the full setup and validation workflow.

---

## 5. Adding a verified profile (example)

Once a title is verified, register a profile (built-in table in
`viewport_profiles.c`, or at runtime via `vp_profile_register()`):

```c
static const vp_profile_t mario_kart_64_2p = {
   .crc1 = 0xXXXXXXXX, .crc2 = 0xYYYYYYYY,   /* from the emulator log */
   .md5  = "",                                 /* optional exact key */
   .layout = VP_LAYOUT_HORIZONTAL_2P,          /* as verified on screen */
   .viewport_count = 2,
   .player_to_viewport = {0, 1, VP_PLAYER_UNKNOWN, VP_PLAYER_UNKNOWN},
   .verified = true,
   .force_layout = false,                      /* trust runtime evidence */
   .note = "Verified 2P stacked split; P1 top, P2 bottom."
};
```

Remember: `player_to_viewport` entries that are not mapped must be
`VP_PLAYER_UNKNOWN` (0 is a valid viewport index).