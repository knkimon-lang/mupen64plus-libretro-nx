/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64Plus-Next - netplay_proto.h                                     *
 *   Local netplay wire protocol (versioned, bounded, validated).            *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

/*
 * Wire format (all multi-byte integers are BIG-ENDIAN on the wire):
 *
 *   off  size  field
 *   0    1     version      (NP_PROTOCOL_VERSION)
 *   1    1     type
 *   2    4     session_id   (u32; 0 for pre-session msgs: HELLO, ANNOUNCE)
 *   6    4     frame        (u32; meaningful for INPUT/START/SYNC/PING/PONG/
 *                            DEGRADE; compared with wraparound-safe sequence
 *                            arithmetic, never with raw < / >)
 *   10   1     sender_slot  (0-3; 0xFF = unassigned/none)
 *   11   1     flags        (type-specific)
 *   12   2     payload_len  (u16, <= NP_MAX_PAYLOAD)
 *   14   N     payload
 *   14+N 2     crc16        (CRC-16/CCITT-FALSE over bytes [0 .. 14+N))
 *
 * Validation rules enforced by np_packet_decode():
 *   - version must equal NP_PROTOCOL_VERSION
 *   - payload_len must be <= NP_MAX_PAYLOAD and the datagram must be exactly
 *     14 + payload_len + 2 bytes
 *   - CRC16 must match
 *   - sender_slot must be <= 3 or 0xFF
 * The session layer additionally validates frame numbers against a bounded
 * (wraparound-safe) window, sender slots against the peer registry, and
 * per-slot connection GENERATIONS against stale/replayed packets from
 * previous connections that reused a slot.
 *
 * Protocol version 2 changes (vs v1):
 *   - INPUT/WELCOME/DISCONNECT/DEGRADE carry a per-slot u8 generation that
 *     is bumped whenever a slot is (re)assigned; packets with a stale
 *     generation are dropped (slot-reuse safety).
 *   - New DEGRADE message: a device that had to neutralize slot S at frame T
 *     (input missing beyond the bounded wait) notifies the session so the
 *     target device neutralizes its OWN port at frame T too. This keeps the
 *     input history identical on every device (deterministic degradation
 *     instead of silent divergence).
 *   - SYNC carries per-slot current frame + generation so peers can detect
 *     frame-counter divergence instead of drifting silently.
 *   - All frame comparisons use sequence-safe arithmetic (see
 *     np_frame_lt/np_frame_le/np_frame_diff) so counters may wrap at 2^32.
 *
 * This module is pure logic: no sockets, no allocation, no platform code.
 */

#ifndef NETPLAY_PROTO_H
#define NETPLAY_PROTO_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NP_PROTOCOL_VERSION   2

#define NP_MAX_PLAYERS        4
#define NP_MAX_PAYLOAD        128
#define NP_MAX_PACKET         (14 + NP_MAX_PAYLOAD + 2)   /* 144 */
#define NP_HEADER_SIZE        14
#define NP_CRC_SIZE           2

#define NP_DEFAULT_PORT       29876
#define NP_DISCOVERY_PORT     29877
#define NP_MULTICAST_GROUP    "239.255.77.88"

#define NP_DEFAULT_DELAY_FRAMES   3
#define NP_MIN_DELAY_FRAMES       2
#define NP_MAX_DELAY_FRAMES       10

/* Frame window for buffered remote input (frames). */
#define NP_FRAME_WINDOW       64

#define NP_SLOT_NONE          0xFFu

/* Message types */
#define NP_MSG_HELLO          0x01  /* client->host: compat identity + name (session_id=0) */
#define NP_MSG_WELCOME        0x02  /* host->client: assigned slot, delay, generation, identity echo */
#define NP_MSG_REJECT         0x03  /* host->client: refusal reason (payload: u8 reason) */
#define NP_MSG_START          0x04  /* host->client: enter lockstep at frame=start_offset */
#define NP_MSG_INPUT          0x05  /* any->any: payload u32 buttons + u8 generation; frame = tagged frame */
#define NP_MSG_PING           0x06  /* keepalive/latency: payload u32 sender_frame */
#define NP_MSG_PONG           0x07  /* echoes the PING's sender_frame */
#define NP_MSG_SYNC           0x08  /* host periodic: host frame + per-slot connectivity/progress/generation */
#define NP_MSG_DISCONNECT     0x09  /* payload: u8 reason + u8 generation */
#define NP_MSG_ANNOUNCE       0x0A  /* host multicast discovery (session_id=0) */
#define NP_MSG_DEGRADE        0x0B  /* neutralization notice: slot S was NEUTRAL at frame T (payload: slot u8, frame u32, generation u8) */

/* Rejection reasons (NP_MSG_REJECT payload) */
#define NP_REJECT_NONE            0
#define NP_REJECT_ROM_MISMATCH    1
#define NP_REJECT_CORE_MISMATCH   2
#define NP_REJECT_PROTO_MISMATCH  3
#define NP_REJECT_SESSION_FULL    4
#define NP_REJECT_NOT_ACCEPTING   5
#define NP_REJECT_INTERNAL        6

/* Disconnect reasons */
#define NP_DISC_USER              1
#define NP_DISC_TIMEOUT           2
#define NP_DISC_HOST_GONE         3
#define NP_DISC_INCOMPATIBLE      4

/* INPUT packet flags */
#define NP_INPUT_FLAG_RELAYED     0x01  /* set by host when relaying another peer's input */

/* SYNC payload layout (host periodic status), v2:
 *   u32 host_frame
 *   per slot 0..3: u8 connected, u8 generation, u32 last_input_frame,
 *                  u32 peer_current_frame
 */
#define NP_SYNC_PAYLOAD_SIZE (4 + NP_MAX_PLAYERS * 10)

/* ANNOUNCE payload layout:
 *   char session_name[24] (NUL-padded)
 *   u16 host_port
 *   u8  md5[16]
 *   u32 core_build_hash
 *   u8  proto_version
 *   u8  slots_used
 */
#define NP_ANNOUNCE_NAME_SIZE 24
#define NP_ANNOUNCE_PAYLOAD_SIZE (NP_ANNOUNCE_NAME_SIZE + 2 + 16 + 4 + 1 + 1)

/* HELLO payload layout:
 *   u8  md5[16]
 *   u32 core_build_hash
 *   u8  proto_version
 *   char name[16] (NUL-padded)
 */
#define NP_NAME_SIZE 16
#define NP_HELLO_PAYLOAD_SIZE (16 + 4 + 1 + NP_NAME_SIZE)

/* WELCOME payload layout (v2):
 *   u8 slot
 *   u8 delay_frames
 *   u8 max_players
 *   u8 proto_version
 *   u8 generation        (per-slot connection generation; bumps on reassignment)
 *   u8 md5[16]           (host identity echo for client-side verification)
 *   u32 core_build_hash
 *   u8 connected_mask    (bit i: slot i currently connected, per host)
 *   u8 generations[4]    (current per-slot generation, per host)
 * The roster lets a joining client know the full peer registry immediately
 * (no waiting for the first periodic SYNC).
 */
#define NP_WELCOME_ROSTER_SIZE (1 + NP_MAX_PLAYERS)
#define NP_WELCOME_PAYLOAD_SIZE (1 + 1 + 1 + 1 + 1 + 16 + 4 + NP_WELCOME_ROSTER_SIZE)

/* INPUT payload layout (v2): u32 buttons + u8 generation */
#define NP_INPUT_PAYLOAD_SIZE 5

/* DISCONNECT payload layout (v2): u8 reason + u8 generation */
#define NP_DISCONNECT_PAYLOAD_SIZE 2

/* DEGRADE payload layout (v2): u8 slot + u32 frame + u8 generation */
#define NP_DEGRADE_PAYLOAD_SIZE 6

/* Compatibility identity exchanged during handshake. */
typedef struct {
   uint8_t  md5[16];          /* full-ROM MD5, raw bytes */
   uint32_t core_build_hash;  /* FNV-1a hash of GIT_VERSION + CORE_NAME */
   uint8_t  proto_version;
} np_compat_t;

/* Decoded packet. */
typedef struct {
   uint8_t  version;
   uint8_t  type;
   uint32_t session_id;
   uint32_t frame;
   uint8_t  sender_slot;      /* NP_SLOT_NONE when unassigned */
   uint8_t  flags;
   uint16_t payload_len;
   uint8_t  payload[NP_MAX_PAYLOAD];
} np_packet_t;

/* --- core utilities (pure) ------------------------------------------- */

/* CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF, no reflection, no xorout). */
uint16_t np_crc16(const uint8_t *data, size_t len);

/* FNV-1a 32-bit hash of the core build identifier. */
uint32_t np_core_build_hash(const char *git_version, const char *core_name);

/* Monotonic microseconds (platform implementation in netplay_proto.c). */
int64_t np_monotonic_us(void);

/* Bounded microsecond sleep (used only by the frame wait path; never on the
 * normal execution path). */
void np_sleep_us(int64_t us);

/* Hex string (32 chars + NUL) -> 16 raw bytes. Returns false on invalid input. */
bool np_md5_hex_to_raw(const char *hex, uint8_t out[16]);

/* --- wraparound-safe frame sequence arithmetic --------------------------
 * Frame numbers are u32 sequence numbers that may wrap at 2^32. All
 * comparisons MUST go through these helpers (signed-difference pattern),
 * never through raw < / > on the unsigned values. */
#define NP_FRAME_LT(a, b)   ((int32_t)((uint32_t)(a) - (uint32_t)(b)) < 0)
#define NP_FRAME_LE(a, b)   ((int32_t)((uint32_t)(a) - (uint32_t)(b)) <= 0)
#define NP_FRAME_GT(a, b)   ((int32_t)((uint32_t)(a) - (uint32_t)(b)) > 0)
#define NP_FRAME_GE(a, b)   ((int32_t)((uint32_t)(a) - (uint32_t)(b)) >= 0)
/* Signed distance a - b in frames (saturating at int32 bounds). */
#define NP_FRAME_DIFF(a, b) ((int32_t)((uint32_t)(a) - (uint32_t)(b)))

/* --- packet encode/decode (pure) -------------------------------------- */

/* Encode a packet into buf. Returns true on success (out_len set), false if
 * bufcap is too small or fields are invalid. */
bool np_packet_encode(const np_packet_t *pkt, uint8_t *buf, size_t bufcap,
                      size_t *out_len);

/* Decode + fully validate a datagram. Returns true only when version,
 * lengths, slot and CRC are all valid. */
bool np_packet_decode(const uint8_t *buf, size_t len, np_packet_t *pkt);

const char *np_msg_name(uint8_t type);
const char *np_reject_name(uint8_t reason);

/* --- typed payload helpers (pure) ------------------------------------- */

bool np_pack_hello(np_packet_t *pkt, const uint8_t md5[16],
                   uint32_t build_hash, const char *name);
bool np_unpack_hello(const np_packet_t *pkt, uint8_t md5[16],
                     uint32_t *build_hash, char name[NP_NAME_SIZE + 1]);

bool np_pack_welcome(np_packet_t *pkt, uint32_t session_id, uint8_t slot,
                     uint8_t delay_frames, uint8_t max_players,
                     uint8_t generation,
                     uint8_t connected_mask,
                     const uint8_t roster_gen[NP_MAX_PLAYERS],
                     const uint8_t host_md5[16], uint32_t host_build_hash);
bool np_unpack_welcome(const np_packet_t *pkt, uint8_t *slot,
                       uint8_t *delay_frames, uint8_t *max_players,
                       uint8_t *generation,
                       uint8_t *connected_mask,
                       uint8_t roster_gen[NP_MAX_PLAYERS],
                       uint8_t host_md5[16], uint32_t *host_build_hash);

bool np_pack_reject(np_packet_t *pkt, uint32_t session_id, uint8_t reason);
bool np_unpack_reject(const np_packet_t *pkt, uint8_t *reason);

bool np_pack_start(np_packet_t *pkt, uint32_t session_id, uint32_t start_offset);

bool np_pack_input(np_packet_t *pkt, uint32_t session_id, uint8_t slot,
                   uint32_t frame, uint32_t buttons, uint8_t generation,
                   uint8_t flags);
bool np_unpack_input(const np_packet_t *pkt, uint8_t *slot, uint32_t *frame,
                     uint32_t *buttons, uint8_t *generation, uint8_t *flags);

bool np_pack_ping(np_packet_t *pkt, uint32_t session_id, uint8_t slot,
                  uint32_t sender_frame);
bool np_pack_pong(np_packet_t *pkt, uint32_t session_id, uint8_t slot,
                  uint32_t echoed_frame);
bool np_unpack_ping_frame(const np_packet_t *pkt, uint32_t *sender_frame);

typedef struct {
   uint8_t  connected;
   uint8_t  generation;
   uint32_t last_input_frame;
   uint32_t peer_current_frame;
} np_sync_slot_t;

bool np_pack_sync(np_packet_t *pkt, uint32_t session_id, uint32_t host_frame,
                  const np_sync_slot_t slots[NP_MAX_PLAYERS]);
bool np_unpack_sync(const np_packet_t *pkt, uint32_t *host_frame,
                    np_sync_slot_t slots[NP_MAX_PLAYERS]);

bool np_pack_disconnect(np_packet_t *pkt, uint32_t session_id,
                        uint8_t slot, uint8_t reason, uint8_t generation);
bool np_unpack_disconnect(const np_packet_t *pkt, uint8_t *reason,
                          uint8_t *generation);

bool np_pack_degrade(np_packet_t *pkt, uint32_t session_id, uint8_t slot,
                     uint32_t frame, uint8_t generation);
bool np_unpack_degrade(const np_packet_t *pkt, uint8_t *slot, uint32_t *frame,
                       uint8_t *generation);

bool np_pack_announce(np_packet_t *pkt, uint16_t host_port,
                      const uint8_t md5[16], uint32_t build_hash,
                      const char *session_name, uint8_t slots_used);
bool np_unpack_announce(const np_packet_t *pkt, uint16_t *host_port,
                        uint8_t md5[16], uint32_t *build_hash,
                        char session_name[NP_ANNOUNCE_NAME_SIZE + 1],
                        uint8_t *slots_used, uint8_t *proto_version);

#ifdef __cplusplus
}
#endif

#endif /* NETPLAY_PROTO_H */
