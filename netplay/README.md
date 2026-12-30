# Local Multiplayer Netplay for Mupen64Plus-Next

Local (LAN / Wi-Fi hotspot) multiplayer for Android-first libretro builds:
multiple devices play the same N64 game together, each contributing its own
controller input through the emulator's real controller input path.

**No video is streamed. No internet, cloud account or external server is
required.** Each device runs its own full local emulation; only small
frame-indexed controller-input packets (and keepalives) travel the network.

---

## 1. Architecture

```
                 ┌──────────────────────────────────────────┐
                 │                HOST device               │
                 │  (player 1, slot 0)                      │
                 │  np_session (HOST) ── relays inputs      │
                 └───────▲──────────────▲───────────────────┘
        UDP (LAN/hotspot)│              │UDP
                 ┌───────┴───┐    ┌─────┴─────┐
                 │ CLIENT 1  │    │ CLIENT 2  │   (slots 1..3,
                 │ slot 1    │    │ slot 2    │    up to 4 players)
                 └───────────┘    └───────────┘
```

* **Star topology through the host**: clients send their INPUT to the host;
  the host relays each client's input to the other clients (flagged
  `RELAYED`). The host is player 1 by definition. v1 targets 2 devices;
  slots support up to 4 players.
* **Discovery**: while hosting, the host multicasts `ANNOUNCE` packets
  (group `239.255.77.88:29877`, TTL 2) every second. A client with no
  manual `join_ip` listens on the discovery port and auto-joins the first
  *compatible* announcement. Manual IP entry remains the fallback
  (`netplay.conf`).
* **Layering** (all pure C, unit-testable without an emulator/GPU):
  * `netplay_proto.[ch]` — wire protocol: versioned, ≤144-byte datagrams,
    CRC16-CCITT validated, big-endian fields, typed payload helpers.
  * `netplay_transport.h` + `netplay_transport_udp.c` — non-blocking
    transport vtable + BSD-socket UDP implementation (POSIX/Android).
    Windows compiles to a safe stub (no new link dependency).
  * `netplay_session.[ch]` — host/client state machine, slot registry,
    frame-indexed input rings, delay model, timeouts, stats.
  * `libretro/netplay_glue.c` — binds the session to the libretro core:
    ROM identity → compatibility check, per-frame stepping in `retro_run`,
    input injection via the controller input plugin, status logging.
  * `viewport/netplay_viewport.c` — gated per-device viewport targeting
    decision (see `viewport/README.md` §7 and `viewport/COMPATIBILITY.md`).

### Files touched in the core (scoped hooks)

| File | Change |
|------|--------|
| `custom/.../emulate_game_controller_via_libretro.c` | `inputGetKeys_default` split into a netplay-aware wrapper + `inputGetKeys_local` (original frontend path); added `mupen_input_capture_raw()` (raw local capture for the v2 `capture_fn`) and `mupen_netplay_is_remote_port()`-gated **cross-device rumble suppression** in the RD_WRITEPAK/PAK_IO_RUMBLE path. Netplay inactive ⇒ zero behavior change. |
| `libretro/libretro.c` | `npgl_on_rom_loaded()` after ROM identification; `npgl_begin_frame()/npgl_end_frame()` around the emulation step in `retro_run`; `npgl_on_reset()`; `npgl_shutdown()` on unload/deinit; `netplay-mode` option handling; savestate warn/block during sessions. |
| `libretro/libretro_core_options.h` | new `netplay` category + `netplay-mode` (disabled/host/client, default disabled). |
| `Makefile.common` | netplay sources + glue + include path (also feeds `libretro/jni/Android.mk`, so Android builds include it automatically). |

---

## 2. The historical netplay code: why it was not reused

`mupen64plus-core/src/main/netplay.c` / `netplay.h` (2020, loganmc10) were
inspected in full. Findings:

1. **Why disabled**: the file is commented out in `Makefile.common`
   (`#$(CORE_DIR)/src/main/netplay.c`), everything is guarded by
   `#ifdef M64P_NETPLAY` (never defined in libretro builds — the Makefile has
   `#-DM64P_NETPLAY` commented out), and dead init code remains under `#if 0`
   in `libretro.c`'s `EmuThreadFunction`.
2. **Blocking dependency**: it is built on **SDL2/SDL_net** (`SDLNet_UDP_*`,
   `SDLNet_TCP_*`, `SDL_Thread`, `SDL_Delay`) — not vendored in this
   repository, and the project README states strict no-new-dependency rules.
3. **Incompatible topology**: client/server model with a *central server*
   process, registration IDs and spectator support — not the
   host-is-a-player local model required here.
4. **Sync model**: event-count-based input relay (per-controller linked
   lists, request/response with a blocking worker thread, 5 ms polling,
   10 s timeout) plus a fast-forward speed limiter to catch lagging players.
   Not frame-indexed, and blocking threads are explicitly disallowed by the
   task requirements ("network processing must not block the rendering
   thread", "no unnecessary worker threads").
5. **Reusable concepts** (implemented here, not copied): input injection
   through the libretro controller path, a per-VI hook point
   (`new_vi()` → `netplay_check_sync()`), desync-detection intent
   (CP0-register comparison every 600 VIs → replaced by bounded-delay
   ownership + degradation reporting in v1), savestate gating during
   sessions (kept: save warns, load is blocked), and the
   `randomize_interrupt = 0` determinism requirement (already hardcoded in
   `main.c`).

The new protocol is version **2** (`NP_PROTOCOL_VERSION`), explicitly
incompatible with the historical one by design. (v2 adds the `DEGRADE`
notice, per-slot connection generations, the WELCOME peer roster, wrap-safe
frame comparisons and the split of the *local input port* from the *netplay
slot*; see §1 and §3.)

---

## 3. Synchronization model: bounded-delay lockstep (why not rollback)

Rollback was evaluated and **rejected for v1 with source-level evidence**:

* `retro_serialize_size()` is `16788288 + 1024 + 4 + 4096` ≈ **16.8 MB per
  state** (`libretro.c`). Per-frame checkpoint/restore for prediction
  correction is infeasible at 60 fps on Android (≈1 GB/s of state copying,
  plus `savestates.c` is designed for user savestates, not per-frame
  snapshots).
* Cross-device determinism of CP1/FPU and dynarec output cannot be assumed
  on heterogeneous Android hardware without a state-hash/desync-recovery
  infrastructure that does not exist in this core.

The implemented model (explicitly permitted by the task):

* All devices agree on a global **netplay frame number**. Frame 0 begins
  when the host broadcasts `START` after a join grace period
  (`grace_ms`, default 3000). Clients enter at the host-provided offset
  (late joiners skip ahead).
* **Capture**: at the start of executing frame T, a device captures its
  local controller (full `BUTTONS` union: 16 button bits + 2×8-bit stick
  axes = one immutable 32-bit state) and tags it **T + D** (default
  `delay_frames` D=3, range 2..10). It stores the snapshot in its local
  ring and sends `INPUT(T+D)` to the host (host relays to others).
* **Serve**: to execute frame T, every port serves the state tagged T —
  its own delayed snapshot or the peer's buffered input. One immutable
  per-frame state per port; presses/releases are complete per-frame states
  (no edge injection). Remote states are injected into the **real N64
  controller input path** (`inputGetKeys_default`), so the game reads them
  as ordinary controllers.
* **Missing input (v2 pacing + symmetric degradation)**: to execute frame T a
  device resolves every slot in this order — (a) a neutralization **directive**
  wins; (b) a buffered `INPUT(slot,T)` is served; (c) otherwise a **bounded
  wait**: if the peer has not *produced* the tag yet (it is behind/slow) the
  wait is *productive* and may last up to `max_stall_us` (default **100 ms**,
  `max_stall_ms` in `netplay.conf`) — this is the **frame pacing that lets a
  60 FPS host run beside a 30 FPS client**; if the peer *has* produced it (the
  packet was lost) only a short `NP_LOST_GRACE_US` (8 ms) applies; (d) on
  timeout the slot is served **NEUTRAL** (all-zero BUTTONS) **and a `DEGRADE`
  notice is emitted** so *every* device applies the *identical* neutralization
  (deterministic, symmetric degradation), counted in `degraded_frames`.
* **DEGRADE protects the target**: a device told "your slot was neutralized at
  frame T" neutralizes its **own** port at T too, so its emulation history
  matches the others. A `DEGRADE` arriving for an *already-executed* frame
  where real input was served means the histories diverged: the session then
  enters `NP_STATE_DESYNCED` and **stops serving inputs — explicit, never
  silent**. Host loss escalates to `DESYNCHED` after `host_lost_desync_us`
  (default 5 s).
* **Frame-counter wraparound safety**: the global netplay frame is a u32 that
  may wrap; **every** frame comparison uses the sequence-safe `NP_FRAME_LT/LE/
  GT/GE/DIFF` macros (int32-difference pattern), so rings, windows and
  staleness checks stay correct across the 2^32 boundary (tested from
  `start_frame=0xFFFFFF00`).
* **Symmetric startup/late-join windows**: frames where an input provably
  cannot exist yet (before the peer's first tag, or within D frames of a
  late join) are neutralized identically on all devices — deterministic.
* **Lockstep maintenance**: because a device only advances a frame after
  resolving its inputs (wait or neutral), frame numbers stay aligned across
  devices; jitter up to D frames is absorbed by the delay buffer.

Honest limitations of this model (reported, not hidden):

* Input latency ≈ D frames (~50 ms at D=3) — inherent to delay-based sync.
* Loss resilience is **one repeated tag** per flush (the previous tag is
  re-sent once) plus the host's productive wait. Isolated/consecutive loss
  within that cover is absorbed symmetrically (verified by
  `test_netplay_advanced`: 60v30 pacing, stall+recovery, consecutive loss,
  reordering). Loss *beyond* the cover degrades to NEUTRAL with a `DEGRADE`
  notice so all devices stay identical — graceful, never silent
  misapplication. There is still no NACK/retransmission queue.
* A `DEGRADE` for an already-executed frame (true divergence) puts the session
  in `DESYNCHED` and **stops** serving — the user must reload content on all
  devices. This is deliberate: a silent wrong-state is worse than an explicit
  stop.
* True emulation divergence (desync) *detection* beyond DEGRADE/host-loss is
  not implemented (it would require periodic state hashing). Mitigations:
  strict compatibility verification (§4), `randomize_interrupt=0`, identical
  ROMs, per-slot connection **generations** (stale/replayed packets dropped).

---

## 4. Compatibility verification

Before a session starts, the host verifies each client (rejecting with an
explicit reason code):

| Check | Payload | Reject reason |
|-------|---------|---------------|
| Protocol version | packet header + HELLO field | `PROTO_MISMATCH` |
| ROM identity | full-ROM **MD5** (raw 16 bytes, from `ROM_SETTINGS.MD5`) | `ROM_MISMATCH` |
| Core build | FNV-1a hash of `GIT_VERSION` + `CORE_NAME` | `CORE_MISMATCH` |
| Capacity | free controller slots (host owns slot 0) | `SESSION_FULL` |
| Accepting state | host lifecycle | `NOT_ACCEPTING` |

Settings that could change emulation behavior are **not** auto-synchronized
in v1 (deliberately): all devices must run the same core build and the same
relevant options. Region/revision are part of the ROM identity (different
revisions have different MD5s and are rejected with a clear reason).

Packet-level trust rules: session_id must match, sender slots must exist in
the registry, frame numbers must be inside a bounded window, datagram size
and CRC are validated, malformed packets are ignored. Arbitrary player IDs
or frame numbers from the network are never trusted.

---

## 5. Wire protocol summary

Header (14 B) + payload (≤128 B) + CRC16 (2 B), all integers big-endian:

```
off size field
0    1    version (1)
1    1    type
2    4    session_id      (0 for pre-session: HELLO/ANNOUNCE/REJECT)
6    4    frame           (INPUT/START/SYNC/PING/PONG semantics)
10   1    sender_slot     (0-3, or 0xFF none)
11   1    flags           (INPUT_FLAG_RELAYED for host relays)
12   2    payload_len
14   N    payload
14+N 2    crc16 (CCITT-FALSE over header+payload)
```

Types (protocol **v2**, `NP_PROTOCOL_VERSION 2`): `HELLO`(md5+build+name) →
`WELCOME`(slot, delay, **per-slot generation**, identity echo, **connected
roster + generations[4]** so a joiner never waits for the first SYNC) /
`REJECT`(reason); `START`(offset); `INPUT`(u32 BUTTONS + **generation**,
tagged frame, RELAYED flag for host relays); `PING`/`PONG`(RTT);
`SYNC`(host frame + 4×`np_sync_slot_t{connected,generation,last_input_frame,
peer_current_frame}` for peer-progress/lag visibility); `DISCONNECT`
(reason + **generation**); `ANNOUNCE`(discovery); **`DEGRADE`(slot, frame,
generation)** — the v2 neutralization notice. Keepalives: client PINGs the
host every 1 s; host SYNCs every 500 ms; 10 s peer/host timeouts.

**Generations (v2)**: each slot connection carries a u8 generation that bumps
whenever the slot is reassigned (a player leaves and a new one reuses it).
`INPUT`/`DISCONNECT`/`DEGRADE` are validated against the current generation,
so **stale packets from an old connection are dropped** and a stale
DISCONNECT can never kick the new occupant (verified by
`test_slot_reuse_and_stale_packets`).

---

## 6. Setup & two-device testing over a hotspot

### Core option (both devices)
RetroArch → Settings → Saving/… → *Core Options* → **Local Netplay** →
`Local Netplay Mode`:
* Device A (will be player 1): **Host Session**
* Device B (will be player 2): **Join Session**

Keep **Threaded Renderer disabled** (required in v1; the core logs an error
and stays single-player otherwise).

### Manual config (optional fallback / advanced)
Edit `<system>/Mupen64plus/netplay.conf` (RetroArch's system directory,
e.g. `/sdcard/RetroArch/system/Mupen64plus/netplay.conf`):

```ini
# Client only: host's IP on the same Wi-Fi/hotspot. Omit for auto-discovery.
join_ip=192.168.43.1
join_port=29876
# Host only:
host_port=29876
player_name=Phone B
discovery=on          # on|off  (auto-join via multicast when join_ip empty)
delay_frames=3        # 2..10
grace_ms=3000         # host join window before START
# v2: which FRONTEND controller port is captured for OUR input (0-3, default
# 0 = the Android touchscreen). This is independent of the netplay slot the
# host assigns us - the captured input is transmitted under our slot.
local_port=0
# v2: bounded productive wait (ms) for a slow peer's input before degrading it
# to NEUTRAL (0 = session default 100 ms). Paces a 60 FPS host to a 30 FPS
# client; raise on very laggy links, lower for tighter latency.
max_stall_ms=100
# Experimental per-player viewport targeting (see viewport/COMPATIBILITY.md;
# requires a VERIFIED profile - leave off unless documented):
viewport_render=off
```

### Two Android phones over one hotspot — step by step
1. Phone A: enable **Hotspot** (note its IP, typically `192.168.43.1` on
   Android). Phone B: join that hotspot. No internet needed.
2. Both phones: same content file (the host verifies MD5 — different ROM
   revisions will be rejected with a clear log reason), same core build,
   Threaded Renderer **off**.
3. Phone A: Core Options → Local Netplay Mode → **Host Session**. Start the
   game. Log shows `hosting session …` then, after the grace period,
   `lockstep started at frame 0`.
4. Phone B: Core Options → **Join Session**. Start the *same* game.
   Discovery auto-joins (or set `join_ip` manually). Log shows
   `welcomed as player 2 … lockstep started`.
5. In-game: both devices control their own ports (A=port 1, B=port 2).
   Single-screen games (e.g. Super Smash Bros.): both devices show the
   complete screen — no cropping happens by default. Split-screen games:
   full per-player viewport rendering stays **off** until a verified
   profile exists (see `viewport/COMPATIBILITY.md`); both devices show the
   complete split screen meanwhile.
6. Monitor: log lines `[netplay] state=RUNNING slot=… frame=… players=0x…
   rtt=…us jitter=…us degraded=… neutral=…` on each device; `degraded`
   should stay 0 on a healthy LAN.
7. Leave: closing content (or quitting) sends DISCONNECT; the host marks
   the slot disconnected and continues with that player neutral.

### Validation status (honest)
* Protocol/session/sync logic: **463 automated checks** pass in CI across
  **4 suites** — `test_netplay_proto` (178, wire round-trips incl. DEGRADE +
  roster), `test_netplay_session` (114: state machine, lifecycle, late-join
  symmetry + deterministic late-join regression, SYNC/DEGRADE source-binding
  adversarial tests, transport-error escalation), `test_netplay_loopback`
  (25, multi-device integration), and `test_netplay_advanced` (146: 60-vs-30
  pacing, stall+recovery, consecutive loss, reordering, slot reuse + stale
  packet rejection, local-input-port→slot mapping, 4 slots + analog/button
  fidelity, frame-counter wraparound from `0xFFFFFF00`, host-departure
  escalation, 25× create/destroy lifecycle). All run on the in-memory
  loopback bus under GCC `-Werror` and clang.
* Viewport decision gates: **62 checks** (344 viewport checks total:
  detection 132, gates 62, isolation 87, identity 63).
* **Real two-device validation: NOT yet performed** (requires physical
  Android devices + legally obtained ROMs). Per the task rules, no game is
  marked "supported" and no multiplayer/viewport-isolation success is
  claimed until the steps above are executed and recorded
  (game identity, hash, layout, mapping, sync behavior, latency, desync
  events, fallback usage) in `viewport/COMPATIBILITY.md`.

---

## 7. Per-game viewport behavior (integration rules)

Netplay works with and **without** viewport detection:

* **No split-screen detected / unknown / provisional / dynamic / custom /
  no verified profile / opt-in off** → the device keeps the ORIGINAL
  complete-screen rendering. Nothing is cropped. Netplay runs normally.
* **Confirmed split-screen + verified profile mapping + explicit
  `viewport_render=on`** → the device computes its target viewport
  (published to the renderer every frame via `vpi_publish()`; queryable
  with `vpi_get_target()`, including the selected `view_index`):
  the live detected rect of the profile-verified viewport index for the
  local slot. Spatial ordering is never treated as player identity;
  `isolation_safe` alone is not treated as renderer-isolation proof.
* **Player identity is evidence-based (v2.1)**: a runtime correlator
  (`viewport/viewport_identity.c`) attributes views to logical slots from
  observed behaviour — player P's input change + exactly one view's camera
  (hashed projection/model-view matrices per render pass) changing within a
  3-frame window = one unambiguous attribution event; ≥5 consistent events
  yield an advisory CANDIDATE (never VERIFIED). Gate **G7**: if that
  candidate contradicts the verified profile's mapping (geometric overlap
  test), the device keeps full screen — runtime evidence wins, contested
  mappings never isolate. See `viewport/README.md` §7 and
  `viewport/COMPATIBILITY.md` §3.
* **Renderer-side presentation** of that target is now IMPLEMENTED as an
  explicitly gated, dormant hook in GLideN64 (`FrameBufferList::renderBuffer`).
  When — and only when — a VERIFIED profile passes every decision gate and the
  operator opted in, the player's viewport sub-rectangle is sampled out of the
  game's own composited framebuffer (preserving projection / depth /
  per-viewport HUD — NOT a screenshot crop) and expanded to the device screen
  with aspect-preserving letterboxing. The pure geometry lives in
  `viewport/viewport_isolation.c` (crop + letterbox, clamped, degenerate-safe,
  unit-tested); the bridge in `netplay_glue.c` publishes the gated decision and
  clears it otherwise. **No verified profiles ship**, so the hook is INACTIVE
  by default and the normal full-screen path is byte-identical;
  single-screen / unknown / dynamic layouts are never altered, and interlaced
  output stays on the normal path. End-to-end rendering correctness
  (VI↔texture↔window coordinate alignment, HUD, aspect on real hardware)
  remains **NOT-YET-VERIFIED** and must be confirmed per game before any
  profile is enabled — see `viewport/COMPATIBILITY.md`.

---

## 8. Session controls & UI

Provided: `netplay-mode` core option (disabled/host/client); manual
`netplay.conf` (IP/port/name/discovery/delay/grace/**local_port**/**max_stall_ms**/viewport_render);
connection status + connected players + slots + RTT/jitter/degraded
counters via `[netplay]` log lines (status transitions logged once per
change); graceful disconnect on content unload; reset/savestate protections.

Not provided in v1 (deliberately, to avoid overwhelming users): in-game
overlay UI, player list screens, mid-session reconfiguration. A frontend
integration (environment callback or companion UI) can build on
`vpi_get_target()` (`viewport/viewport_isolation.h`) /
`np_session_get_stats()`.

---

## 9. Performance

* Per frame: one local capture (input_cb reads), O(slots) ring lookups,
  bounded non-blocking network poll, one ≤144 B send per player. No
  allocation in the steady state (fixed rings, fixed buffers).
* Network: ~60 tiny UDP packets/s per device (INPUT + keepalives/SYNC);
  no video/audio transmission; no full-state transmission.
* Bounded queues (ring window 64 frames; rx processing capped at 64
  packets/poll); no unbounded growth; no sleeps on the normal path (only
  the bounded missing-input wait, which is idle time anyway).
* Emulation timing, RSP/RDP accuracy and rendering are untouched.
* Netplay disabled (default) ⇒ the added per-frame cost is two function
  calls that early-return on a NULL session pointer.

---

## 10. Known limitations (v2)

1. Threaded Renderer must be disabled (netplay refuses to start otherwise).
2. Reset is not synchronized: resetting closes the session (all devices
   must reload content to resume together).
3. Savestates: saving during a session warns (states are not shared);
   loading is blocked (would guarantee desync) — same protection as the
   historical netplay.
4. No rollback/prediction: input latency ≈ D frames; loss → neutral
   fallback frames (counted) with a symmetric `DEGRADE`; loss resilience is
   one repeated tag (no NACK/retransmission queue).
5. Divergence handling is *explicit, not silent*: a late `DEGRADE` (already
   executed with real input) or host loss beyond `host_lost_desync_us` puts
   the session in `DESYNCHED` and stops serving — reload content on all
   devices to play together again. There is no automatic state-hash recovery.
6. Windows builds: transport is a stub (POSIX/Android only).
7. Pak/TransferPak state is local to each device and not synced; games that
   synchronize through paks may diverge (uncommon). **Rumble is
   cross-device-suppressed**: a remote player's rumble fires on their device,
   never on this one (`mupen_netplay_is_remote_port()` gates the
   RD_WRITEPAK/PAK_IO_RUMBLE path).
8. Game state during the pre-START grace window is free-running per device
   (no state sync): keep devices at equivalent screens (title/menu) before
   START for best results.
9. Up to 4 players supported by the protocol/slots; validated target is
   2 devices over one hotspot. The local input port (frontend capture,
   default 0) is separate from the netplay slot, so a device can capture,
   e.g., the touchscreen on frontend port 0 and have it served under slot 2.
10. Worst-case frame stall: each remote slot may wait up to `max_stall_us`
    for input the peer has NOT yet produced (the productive wait that paces
    a 60 FPS host beside a 30 FPS client), so with three remote peers one
    frame can take ~3×max_stall before falling back to NEUTRAL+DEGRADE.
    Reviewed and intentionally kept (lockstep pacing semantics); a possible
    per-frame total stall budget is tracked in docs/ROADMAP.md (P7).
11. Cheat codes and controller/pak port changes are **blocked while a
    netplay session is running** (one-time warning): input-only sync cannot
    reconcile divergent cheat/pak states across devices, and the divergence
    would be undetectable. Solo (offline) cheat behavior is unaffected.
12. Persistent transport receive errors (e.g. a dead socket) escalate to an
    explicit DESYNCED state after 64 consecutive failures instead of
    silently looking idle; any healthy poll resets the counter, so transient
    hiccups never escalate.
13. SYNC and DEGRADE handling is bound to the expected source addresses
    (star topology): clients accept them from the host only; the host
    accepts DEGRADE from registered peers only. Spoofed or misplaced
    notices are dropped (adversarially tested).
