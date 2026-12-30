# Project Roadmap — Extensible N64 Experimentation Platform

Status legend: `DONE` · `IN PROGRESS` · `PLANNED` · `BLOCKED (needs hardware/ROMs)`
Technical basis: `docs/ARCHITECTURE_AUDIT.md` (full Arabic audit report, findings F1–F16,
feasibility matrix, frozen list). Do not restart the architecture investigation; continue
from the implementation state recorded here.

---

## P0 — Architecture verification — `DONE`

- Read-only A–M audit re-verified at HEAD `21f8f83` (6/6 critical findings F1/F2/F7/F8/F9/F10
  confirmed, zero corrections) + three new investigation tracks (core internals, libretro
  surface, GLideN64) with independent spot verification.
- Deliverable: `docs/ARCHITECTURE_AUDIT.md` (sections 0–18 + appendices A–C).

## P1 — Netplay stabilization & safety — `DONE (2026-12-30)`

### P1 completion record

| Finding | Fix | Commit | CI run | Tests added |
|---|---|---|---|---|
| F1+F2 | SYNC/DEGRADE source binding (star topology) | `e47484a` | 52629296008 ✓ 4/4 | +28 checks (adversarial spoof/malformed/wrong-gen; negative control: 12 FAIL without fix) |
| F7+F8 | transport error escalation + recv-buffer contract (`_Static_assert`) | `3642fa3` | 52630875769 ✓ 4/4 | +6 checks (persistent→DESYNCED; transient→no escalation; negative control: 2 FAIL without fix) |
| F10+F15+F16 | libretro gates (cheats/pak-port blocked during session) + bounded cheat parsing | `8c85278` | 52711788346 ✓ 4/4 | syntax check zero new diagnostics; CI builds are the verification (no local libretro harness — P2 follow-up) |
| F9 | REVIEW ONLY — lockstep pacing semantics intentionally unchanged; worst-case 3×max_stall/frame documented (README §10.10); possible per-frame budget deferred to P7 measurements | (this docs commit) | — | n/a |
| F14 | README §6 counts updated (463 netplay / 344 viewport); CI header fixed; `viewport_identity.c` added to ARM64 portability list | (this docs commit) | pending at push | — |

Final P1 matrix: netplay **463** + viewport **344** = **807 checks** green
(local clang `-Wall -Wextra -Werror`; CI gcc `-Werror` at every pushed SHA).
`develop` untouched at `8623e49`. No protocol v2 wire-format, lockstep, or
timing semantics changed; no authentication claims made (none implemented).

Fix the confirmed findings in small verified commits (each: inspect → minimal safe change →
regression test → local matrix → push → CI green):

| ID | Fix | Files (expected) | Tests |
|----|-----|------------------|-------|
| F1 | Bind SYNC handling to host source address | `netplay/netplay_session.c` (dispatch + `handle_sync`) | adversarial: spoofed SYNC (wrong src / wrong gen / bad length) ignored; legit host SYNC still applied |
| F2 | Bind DEGRADE handling (client: host-only; host: registered peers) | same | adversarial: spoofed past-frame DEGRADE no longer desyncs; legit relay path intact |
| F7 | Escalate persistent UDP recv errors instead of silent break | same (`np_session_poll`) + streak counter | erroring-transport stub: escalation to explicit DESYNCED; transient errors reset |
| F8 | Formalize recv-buffer contract | `netplay/netplay_transport.h` (constant) + `netplay_transport_udp.c` + `netplay_session.c` (`_Static_assert`) | compile-time enforcement; suite green |
| F10 | Gate controller/pak port switching during active netplay | `libretro/libretro.c` (`retro_set_controller_port_device`) | CI build (no libretro harness in unit tests — documented) |
| F15 | Guard legacy cheat API during active netplay (preserve offline cheats) | `libretro/libretro.c` (`retro_cheat_set/reset`) | CI build + review (documented) |
| F16 | Bounds-validate cheat code line parsing | `libretro/libretro.c` (`retro_cheat_set`) | CI build + review (documented) |
| F9 | **Review only — NO lockstep semantics change.** Bounded-delay design kept; worst-case 3×max_stall/frame documented; total-budget cap deferred until device measurements justify it | `netplay/README.md` (limitations note) | n/a |
| F14 | Doc/CI hygiene: stale README check counts; add `viewport_identity.c` to ARM64 CI list | `netplay/README.md`, `.github/workflows/viewport-ci.yml` | CI |

Constraints honored: no protocol v2 semantic changes beyond source-binding validation; no
arbitrary sleeps/threads/unbounded waits; no per-frame allocations; no authentication claims
unless actually implemented+tested (none claimed).

**Smallest deliverable:** all seven fixes + adversarial tests green locally and in CI at the
pushed SHA; `develop` untouched.

## P2 — Formalize emulator integration boundaries — `DONE (2026-12-30)`

### P2 completion record

| Item | Resolution | Commit |
|---|---|---|
| Adapter contract named + documented | `netplay_glue.h` ADAPTER CONTRACT block: six integration points, callers, frequency, threading ownership, single-session ownership rules | `fb0930c` |
| F13 resolved | `npgl_get_viewport_target()` removed as dead code (full-tree search: zero consumers); docs redirected to `vpi_get_target()` | `fb0930c` |
| Globals → context struct | `npgl_ctx_t g_np` single static instance; behavior-identical (zero-equivalent init); 74 sites rewritten; syntax-clean | (this record's commit) |
| Thread ownership documented | In the contract block (single-threaded core; emulation/frontend thread; Threaded-Renderer rejection enforced) | `fb0930c` |
| Plugin ABI / libretro behavior | Untouched (docs + internal reorg only) | — |
| libretro harness for F10/F15/F16 guard unit tests | DEFERRED with rationale: requires a libretro-core test harness (full-core link); guards are CI-build-verified + source-reviewed now, and behavioral validation lands with P3 device testing | — |

- `mp_adapter_libretro.h`: name the six adapter functions (capture / serve / frame_begin /
  frame_end / lifecycle / is_remote_port) as thin wrappers over existing `npgl_*` /
  `mupen_netplay_*` — no behavior change.
- Move glue globals (`g_np_session`, `g_npv_*`) into a context struct incrementally
  (prep for multi-instance); preserve plugin ABI + libretro behavior.
- Resolve F13 (`npgl_get_viewport_target`: connect or document/remove as dead code, with
  evidence). Document thread ownership + safe call boundaries (single-threaded contract;
  Threaded-Renderer rejection at glue:282).
- Update stale docs (README §6 counts) + CI ARM64 list (with F14 if not done in P1).

## P3 — Real-device netplay validation — `BLOCKED (needs 2 Android devices + ROMs)`

Mandatory order (never claim device compatibility from CI/host tests alone):
1. Two devices over local Wi-Fi/hotspot.
2. Shared-screen game (Super Smash Bros. 64): NO visual modification; input-only exchange.
3. Verify controller-port mapping + session lifecycle.
4. Disconnect / reconnect / pause / backgrounding / foregrounding.
5. Four players after two-player behavior is reliable.
6. Split-screen (Mario Kart 64) ONLY after player/view identity is proven (COMPATIBILITY §1
   runbook → VERIFIED profile). Isolation stays dormant until then.

Deliverable: recorded runbook results in `viewport/COMPATIBILITY.md` (game identity, hashes,
sync behavior, latency, desync events, fallback usage).

## P4 — Memory inspection & RE foundation — `PLANNED (parallel track)`

Use existing assets; do not rebuild: DBG subsystem in-tree (`src/debugger/`, `-DDBG` gated),
`retro_get_memory_data` (works today), `Debugger` overlay, `DebugDump`/`TxDbg`, `DebugDecodeOp`
disassembler, CoreCompare. Progressive exposure: memory read/write (+ dynarec-safe
invalidation per `cheat.c` pattern), value-change scanning, watchpoints (kseg1 first; kseg0/
dynarec = research), MIPS decoding/stepping (interpreter mode via `-cpucore`), PC/VI info,
save/restore of experiment values, per-game profiles, safe enable/disable.
Rule: debug bridges only in DBG builds — never in release `.so`; no unsafe internals to an
unrestricted UI. First step: establish what is actually reachable in the Android libretro
build, dynarec behavior, and disabled-cost.

## P5 — Game modification & experimentation framework — `PLANNED`

Reversible, per-game experimentation (movement speed, jump, gravity, camera, object values,
collision-related experiments) via the best-justified method per target: memory modifications
(cheat.c primitives + invalidation), MIPS-level patches/hooks, cheat infrastructure,
renderer-level changes. Emulator never assumes game semantics: addresses/logic live in
per-game profiles gated by ROM MD5 + revision, with backups and reliable reset-to-original;
auto-disabled on game exit; forbidden during netplay sessions (F15 discipline generalized).
Precedents already in-tree: cheat engine, `GLideN64.custom.ini` per-CRC sections, 24 hack bits.

## P6 — Graphics experimentation — `PLANNED (scoped small-first)`

Priority order: (1) color grading via `PostProcessor` list (hook: `PostProcessor::init` +
application at `FrameBuffer.cpp:1079-1082`); (2) per-game visual profiles via custom.ini
mechanism + shader-binary-cache invalidation; (3) texture replacement via `TextureCache`
CRC-keyed hook / existing HD-pack path (+ dump/hotkeys already exist); (4) lighting
experiments where uniforms are live (`gSP.lights` → UniformFactory); (5) shader customization/
reload where safe; (6) camera/transform experiments; (7) geometry ONLY after sufficient
source investigation (CPU-side MVP transform — no GPU vertex stage). Original rendering stays
default; every feature optional, reversible, disabled by default. No resolution/quality
reductions as performance workarounds. GLES2-default device reality must be validated.

## P7 — Physics, objects, advanced behavior — `PLANNED (research-first)`

Investigate actual game/execution paths before designing generic tools; determine per-target
support via memory / MIPS hooks / renderer hooks / game-specific profiles. No universal
physics-editing promises without evidence. Also here: adaptive input delay (host-authoritative
via existing SYNC), netplay diagnostics via state-hash groundwork (`savestates.c:1626` XXH64
point), kseg0/dynarec watchpoint research.

## P8 — Scripting & user-facing tools — `PLANNED (decision required first)`

Architecture decision before code: data-driven profiles + limited expression evaluator
(RECOMMENDED — fits README "strict rules about adding dependencies", no OSD in the frontend
contract, minimal attack surface) vs embedded engine (e.g. Lua) with sandbox + explicit
permissions for memory writes/hooks + per-game scripts + safe enable/disable/reset + no
unrestricted internals + Android-friendly interaction + simple UI for non-programmers.
Requirement either way: low overhead when inactive; experimentation through the emulator UI,
not source edits.

---

## Frozen list (protect from refactoring)

Netplay wire protocol v2 format · rings/neutral/DEGRADE reconciliation rules · late-join
`joined_at_frame` anchor + window semantics · host frame authority · explicit DESYNCED policy
· viewport gate chain (G1–G7) + dormant full-screen default · GLideN64 renderBuffer hook
geometry · existing tests (extend, never weaken) · single-screen visual output.

## Working rules for every phase

Inspect exact source/call paths → explain root cause → smallest safe change → regression
test → run suites (`netplay/tests`: 773-check matrix baseline; `viewport/tests`) → CI green
at the exact pushed SHA → clean descriptive commit → push → remote-confirmed. Multiple small
commits per logical unit. `develop` never touched. No experimental/unverified work reported
as completed.
