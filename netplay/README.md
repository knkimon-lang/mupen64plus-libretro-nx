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
| `custom/.../emulate_game_controller_via_libretro.c` | `inputGetKeys_default` split into a netplay-aware wrapper + `inputGetKeys_local` (original frontend path); added `mupen_input_capture_raw()`. Netplay inactive ⇒ zero behavior change. |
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

The new protocol is version 1 (`NP_PROTOCOL_VERSION`), explicitly
incompatible with the historical one by design.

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
* **Missing input**: bounded wait (`wait_budget_us`, default 8 ms) with
  non-blocking polls only; then **NEUTRAL** (all-zero BUTTONS) fallback with
  a counted, logged degradation. Late packets are validated against a frame
  window and buffered by frame index — **a late packet is never applied to a
  different frame**.
* **Symmetric startup/late-join windows**: frames where an input provably
  cannot exist yet (before the peer's first tag, or within D frames of a
  late join) are neutralized identically on all devices — deterministic.
* **Lockstep maintenance**: because a device only advances a frame after
  resolving its inputs (wait or neutral), frame numbers stay aligned across
  devices; jitter up to D frames is absorbed by the delay buffer.

Honest limitations of this model (reported, not hidden):

* Input latency ≈ D frames (~50 ms at D=3) — inherent to delay-based sync.
* Packet loss beyond the wait budget produces visible NEUTRAL frames
  (counted in `degraded_frames`, logged). v1 has no retransmission/NACK;
  host `SYNC` carries per-slot connectivity + last input frame for lag
  visibility. Recovery on loss is graceful (neutral), never silent
  misapplication.
* True emulation divergence (desync) detection is not implemented in v1
  (it would require periodic state hashing). Mitigations: strict
  compatibility verification (§4), `randomize_interrupt=0`, identical ROMs.
  Divergence, if it occurs, requires rejoining.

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

Types: `HELLO`(md5+build+name) → `WELCOME`(slot, delay, identity echo) /
`REJECT`(reason); `START`(offset); `INPUT`(u32 BUTTONS, tagged frame);
`PING`/`PONG`(RTT); `SYNC`(host frame + per-slot connectivity/last input);
`DISCONNECT`(reason); `ANNOUNCE`(discovery). Keepalives: client PINGs the
host every 1 s; host SYNCs every 500 ms; 10 s peer/host timeouts.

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
* Protocol/session/sync logic: **259 automated checks** pass in CI
  (3 suites incl. multi-device loopback integration with deterministic
  loss/reorder injection).
* Viewport decision gates: **37 checks** (150 viewport checks total).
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
  (`npgl_get_viewport_target()`): the live detected rect of the
  profile-verified viewport index for the local slot. Spatial ordering is
  never treated as player identity; `isolation_safe` alone is not treated
  as renderer-isolation proof.
* **Renderer-side presentation** of that target is a separate, explicitly
  gated step that is NOT enabled in v1 (no game has passed real-game
  validation yet). Design notes for implementers: isolate at the
  framebuffer→window presentation transform (source-rect zoom preserving
  the rendered projection/scissor/depth state — not a screenshot crop),
  keep per-player HUD (drawn inside each viewport by the game), preserve
  aspect/resolution scaling, never alter the default path, and re-verify
  per game before enabling. Games that cannot be safely isolated stay
  full-screen (unsupported), per `viewport/COMPATIBILITY.md`.

---

## 8. Session controls & UI (v1)

Provided: `netplay-mode` core option (disabled/host/client); manual
`netplay.conf` (IP/port/name/discovery/delay/grace/viewport_render);
connection status + connected players + slots + RTT/jitter/degraded
counters via `[netplay]` log lines (status transitions logged once per
change); graceful disconnect on content unload; reset/savestate protections.

Not provided in v1 (deliberately, to avoid overwhelming users): in-game
overlay UI, player list screens, mid-session reconfiguration. A frontend
integration (environment callback or companion UI) can build on
`npgl_get_viewport_target()` / `np_session_get_stats()`.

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

## 10. Known limitations (v1)

1. Threaded Renderer must be disabled (netplay refuses to start otherwise).
2. Reset is not synchronized: resetting closes the session (all devices
   must reload content to resume together).
3. Savestates: saving during a session warns (states are not shared);
   loading is blocked (would guarantee desync) — same protection as the
   historical netplay.
4. No rollback/prediction: input latency ≈ D frames; loss → neutral
   fallback frames (counted); no NACK/retransmission yet.
5. No desync detection/recovery (no state hashing); divergence requires
   rejoining.
6. Windows builds: transport is a stub (POSIX/Android only in v1).
7. Pak/TransferPak/rumble state is local to each device and not synced;
   games that synchronize through paks may diverge (uncommon).
8. Game state during the pre-START grace window is free-running per device
   (no state sync): keep devices at equivalent screens (title/menu) before
   START for best results.
9. Up to 4 players supported by the protocol/slots; validated target is
   2 devices over one hotspot.