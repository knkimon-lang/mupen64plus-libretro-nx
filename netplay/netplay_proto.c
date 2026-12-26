/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64Plus-Next - netplay_proto.c                                     *
 *   Local netplay wire protocol implementation (pure logic).                *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

/* Expose POSIX clock/sleep declarations even under strict -std=c11
 * (glibc hides them when __STRICT_ANSI__ is defined). Harmless on
 * Android/bionic and ignored on Windows (guarded below). */
#if !defined(_WIN32)
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif

#include <string.h>
#include <stdio.h>
#include "netplay_proto.h"
#include "netplay_transport.h"

#if defined(_WIN32)
#include <windows.h>
int64_t np_monotonic_us(void)
{
   static LARGE_INTEGER freq;
   static int have_freq = 0;
   LARGE_INTEGER t;
   if (!have_freq)
   {
      QueryPerformanceFrequency(&freq);
      have_freq = 1;
   }
   QueryPerformanceCounter(&t);
   return (int64_t)((double)t.QuadPart * 1000000.0 / (double)freq.QuadPart);
}
void np_sleep_us(int64_t us)
{
   if (us <= 0) return;
   Sleep((DWORD)((us + 999) / 1000));
}
#else
#include <time.h>
#include <unistd.h>
int64_t np_monotonic_us(void)
{
   struct timespec ts;
#if defined(CLOCK_MONOTONIC)
   if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
      return 0;
#else
   if (clock_gettime(CLOCK_REALTIME, &ts) != 0)
      return 0;
#endif
   return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}
void np_sleep_us(int64_t us)
{
   if (us <= 0) return;
   struct timespec ts;
   ts.tv_sec = (time_t)(us / 1000000);
   ts.tv_nsec = (long)(us % 1000000) * 1000;
   nanosleep(&ts, NULL);
}
#endif

/* --- CRC-16/CCITT-FALSE ------------------------------------------------ */

uint16_t np_crc16(const uint8_t *data, size_t len)
{
   uint16_t crc = 0xFFFF;
   for (size_t i = 0; i < len; ++i)
   {
      crc ^= (uint16_t)data[i] << 8;
      for (int b = 0; b < 8; ++b)
      {
         if (crc & 0x8000)
            crc = (uint16_t)((crc << 1) ^ 0x1021);
         else
            crc = (uint16_t)(crc << 1);
      }
   }
   return crc;
}

/* --- FNV-1a build hash -------------------------------------------------- */

uint32_t np_core_build_hash(const char *git_version, const char *core_name)
{
   uint32_t h = 2166136261u;
   const char *s;
   for (int which = 0; which < 2; ++which)
   {
      s = which == 0 ? (git_version ? git_version : "")
                     : (core_name ? core_name : "");
      for (; *s; ++s)
      {
         h ^= (uint8_t)*s;
         h *= 16777619u;
      }
      h ^= 0x00; /* separator */
      h *= 16777619u;
   }
   return h;
}

/* --- md5 hex helpers ---------------------------------------------------- */

static int hex_nibble(char c)
{
   if (c >= '0' && c <= '9') return c - '0';
   if (c >= 'a' && c <= 'f') return c - 'a' + 10;
   if (c >= 'A' && c <= 'F') return c - 'A' + 10;
   return -1;
}

bool np_md5_hex_to_raw(const char *hex, uint8_t out[16])
{
   if (hex == NULL || out == NULL)
      return false;
   for (int i = 0; i < 16; ++i)
   {
      int hi = hex_nibble(hex[i * 2]);
      int lo = hex_nibble(hex[i * 2 + 1]);
      if (hi < 0 || lo < 0)
         return false;
      out[i] = (uint8_t)((hi << 4) | lo);
   }
   return true;
}

/* --- address formatting (portable; no inet dependencies) ---------------- */

void np_addr_format(const np_addr_t *a, char *buf, size_t bufcap)
{
   /* Convention: addr_be holds the address as a big-endian numeric value,
    * i.e. 10.0.0.1 is 0x0A000001 on every host. */
   if (a == NULL || buf == NULL || bufcap == 0)
      return;
   uint32_t v = a->addr_be;
   snprintf(buf, bufcap, "%u.%u.%u.%u:%u",
            (unsigned)((v >> 24) & 0xFF), (unsigned)((v >> 16) & 0xFF),
            (unsigned)((v >> 8) & 0xFF), (unsigned)(v & 0xFF),
            (unsigned)a->port);
}

/* --- big-endian helpers -------------------------------------------------- */

static void put_u16(uint8_t *p, uint16_t v)
{
   p[0] = (uint8_t)(v >> 8);
   p[1] = (uint8_t)(v & 0xFF);
}

static void put_u32(uint8_t *p, uint32_t v)
{
   p[0] = (uint8_t)(v >> 24);
   p[1] = (uint8_t)(v >> 16);
   p[2] = (uint8_t)(v >> 8);
   p[3] = (uint8_t)(v & 0xFF);
}

static uint16_t get_u16(const uint8_t *p)
{
   return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t get_u32(const uint8_t *p)
{
   return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
          ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void put_name(uint8_t *dst, size_t dst_size, const char *name)
{
   size_t i = 0;
   if (name != NULL)
      for (; i + 1 < dst_size && name[i]; ++i)
         dst[i] = (uint8_t)name[i];
   for (; i < dst_size; ++i)
      dst[i] = 0;
}

static void get_name(const uint8_t *src, size_t src_size, char *dst, size_t dst_size)
{
   size_t i = 0;
   for (; i + 1 < src_size && i + 1 < dst_size && src[i]; ++i)
      dst[i] = (char)src[i];
   dst[i] = '\0';
}

/* --- packet encode/decode ------------------------------------------------ */

bool np_packet_encode(const np_packet_t *pkt, uint8_t *buf, size_t bufcap,
                      size_t *out_len)
{
   if (pkt == NULL || buf == NULL || out_len == NULL)
      return false;
   if (pkt->payload_len > NP_MAX_PAYLOAD)
      return false;
   if (pkt->sender_slot != NP_SLOT_NONE && pkt->sender_slot >= NP_MAX_PLAYERS)
      return false;

   size_t total = NP_HEADER_SIZE + (size_t)pkt->payload_len + NP_CRC_SIZE;
   if (bufcap < total)
      return false;

   buf[0] = NP_PROTOCOL_VERSION;
   buf[1] = pkt->type;
   put_u32(&buf[2], pkt->session_id);
   put_u32(&buf[6], pkt->frame);
   buf[10] = pkt->sender_slot;
   buf[11] = pkt->flags;
   put_u16(&buf[12], pkt->payload_len);
   if (pkt->payload_len > 0)
      memcpy(&buf[NP_HEADER_SIZE], pkt->payload, pkt->payload_len);

   uint16_t crc = np_crc16(buf, NP_HEADER_SIZE + (size_t)pkt->payload_len);
   put_u16(&buf[NP_HEADER_SIZE + (size_t)pkt->payload_len], crc);

   *out_len = total;
   return true;
}

bool np_packet_decode(const uint8_t *buf, size_t len, np_packet_t *pkt)
{
   if (buf == NULL || pkt == NULL)
      return false;
   if (len < NP_HEADER_SIZE + NP_CRC_SIZE)
      return false;
   if (buf[0] != NP_PROTOCOL_VERSION)
      return false;

   uint16_t payload_len = get_u16(&buf[12]);
   if (payload_len > NP_MAX_PAYLOAD)
      return false;
   if (len != (size_t)NP_HEADER_SIZE + payload_len + NP_CRC_SIZE)
      return false;

   uint8_t slot = buf[10];
   if (slot != NP_SLOT_NONE && slot >= NP_MAX_PLAYERS)
      return false;

   /* CRC covers header + payload. */
   uint16_t crc_calc = np_crc16(buf, NP_HEADER_SIZE + (size_t)payload_len);
   uint16_t crc_wire = get_u16(&buf[NP_HEADER_SIZE + (size_t)payload_len]);
   if (crc_calc != crc_wire)
      return false;

   pkt->version = buf[0];
   pkt->type = buf[1];
   pkt->session_id = get_u32(&buf[2]);
   pkt->frame = get_u32(&buf[6]);
   pkt->sender_slot = slot;
   pkt->flags = buf[11];
   pkt->payload_len = payload_len;
   if (payload_len > 0)
      memcpy(pkt->payload, &buf[NP_HEADER_SIZE], payload_len);
   return true;
}

const char *np_msg_name(uint8_t type)
{
   switch (type)
   {
      case NP_MSG_HELLO:      return "HELLO";
      case NP_MSG_WELCOME:    return "WELCOME";
      case NP_MSG_REJECT:     return "REJECT";
      case NP_MSG_START:      return "START";
      case NP_MSG_INPUT:      return "INPUT";
      case NP_MSG_PING:       return "PING";
      case NP_MSG_PONG:       return "PONG";
      case NP_MSG_SYNC:       return "SYNC";
      case NP_MSG_DISCONNECT: return "DISCONNECT";
      case NP_MSG_ANNOUNCE:   return "ANNOUNCE";
      case NP_MSG_DEGRADE:    return "DEGRADE";
      default:                return "UNKNOWN";
   }
}

const char *np_reject_name(uint8_t reason)
{
   switch (reason)
   {
      case NP_REJECT_ROM_MISMATCH:   return "ROM mismatch";
      case NP_REJECT_CORE_MISMATCH:  return "core build mismatch";
      case NP_REJECT_PROTO_MISMATCH: return "protocol version mismatch";
      case NP_REJECT_SESSION_FULL:   return "session full";
      case NP_REJECT_NOT_ACCEPTING:  return "host not accepting players";
      case NP_REJECT_INTERNAL:       return "internal error";
      default:                       return "unknown";
   }
}

/* --- typed helpers -------------------------------------------------------- */

static bool fill_header(np_packet_t *pkt, uint8_t type, uint32_t session_id,
                        uint32_t frame, uint8_t slot, uint8_t flags,
                        const uint8_t *payload, uint16_t payload_len)
{
   if (payload_len > NP_MAX_PAYLOAD)
      return false;
   pkt->version = NP_PROTOCOL_VERSION;
   pkt->type = type;
   pkt->session_id = session_id;
   pkt->frame = frame;
   pkt->sender_slot = slot;
   pkt->flags = flags;
   pkt->payload_len = payload_len;
   if (payload_len > 0 && payload != NULL)
      memcpy(pkt->payload, payload, payload_len);
   else if (payload_len > 0)
      return false;
   return true;
}

bool np_pack_hello(np_packet_t *pkt, const uint8_t md5[16],
                   uint32_t build_hash, const char *name)
{
   uint8_t pl[NP_HELLO_PAYLOAD_SIZE];
   if (md5 == NULL)
      return false;
   memcpy(&pl[0], md5, 16);
   put_u32(&pl[16], build_hash);
   pl[20] = NP_PROTOCOL_VERSION;
   put_name(&pl[21], NP_NAME_SIZE, name);
   return fill_header(pkt, NP_MSG_HELLO, 0, 0, NP_SLOT_NONE, 0,
                      pl, (uint16_t)sizeof(pl));
}

bool np_unpack_hello(const np_packet_t *pkt, uint8_t md5[16],
                     uint32_t *build_hash, char name[NP_NAME_SIZE + 1])
{
   if (pkt->type != NP_MSG_HELLO || pkt->payload_len != NP_HELLO_PAYLOAD_SIZE)
      return false;
   if (pkt->payload[20] != NP_PROTOCOL_VERSION)
      return false;
   if (md5) memcpy(md5, &pkt->payload[0], 16);
   if (build_hash) *build_hash = get_u32(&pkt->payload[16]);
   if (name) get_name(&pkt->payload[21], NP_NAME_SIZE, name, NP_NAME_SIZE + 1);
   return true;
}

bool np_pack_welcome(np_packet_t *pkt, uint32_t session_id, uint8_t slot,
                     uint8_t delay_frames, uint8_t max_players,
                     uint8_t generation,
                     uint8_t connected_mask,
                     const uint8_t roster_gen[NP_MAX_PLAYERS],
                     const uint8_t host_md5[16], uint32_t host_build_hash)
{
   uint8_t pl[NP_WELCOME_PAYLOAD_SIZE];
   if (slot >= NP_MAX_PLAYERS || host_md5 == NULL || roster_gen == NULL)
      return false;
   pl[0] = slot;
   pl[1] = delay_frames;
   pl[2] = max_players;
   pl[3] = NP_PROTOCOL_VERSION;
   pl[4] = generation;
   memcpy(&pl[5], host_md5, 16);
   put_u32(&pl[21], host_build_hash);
   pl[25] = connected_mask;
   for (int i = 0; i < NP_MAX_PLAYERS; ++i)
      pl[26 + i] = roster_gen[i];
   return fill_header(pkt, NP_MSG_WELCOME, session_id, 0, NP_SLOT_NONE, 0,
                      pl, (uint16_t)sizeof(pl));
}

bool np_unpack_welcome(const np_packet_t *pkt, uint8_t *slot,
                       uint8_t *delay_frames, uint8_t *max_players,
                       uint8_t *generation,
                       uint8_t *connected_mask,
                       uint8_t roster_gen[NP_MAX_PLAYERS],
                       uint8_t host_md5[16], uint32_t *host_build_hash)
{
   if (pkt->type != NP_MSG_WELCOME || pkt->payload_len != NP_WELCOME_PAYLOAD_SIZE)
      return false;
   if (pkt->payload[0] >= NP_MAX_PLAYERS)
      return false;
   if (pkt->payload[3] != NP_PROTOCOL_VERSION)
      return false;
   if (slot) *slot = pkt->payload[0];
   if (delay_frames) *delay_frames = pkt->payload[1];
   if (max_players) *max_players = pkt->payload[2];
   if (generation) *generation = pkt->payload[4];
   if (host_md5) memcpy(host_md5, &pkt->payload[5], 16);
   if (host_build_hash) *host_build_hash = get_u32(&pkt->payload[21]);
   if (connected_mask) *connected_mask = pkt->payload[25];
   if (roster_gen)
      for (int i = 0; i < NP_MAX_PLAYERS; ++i)
         roster_gen[i] = pkt->payload[26 + i];
   return true;
}

bool np_pack_reject(np_packet_t *pkt, uint32_t session_id, uint8_t reason)
{
   uint8_t pl = reason;
   return fill_header(pkt, NP_MSG_REJECT, session_id, 0, NP_SLOT_NONE, 0,
                      &pl, 1);
}

bool np_unpack_reject(const np_packet_t *pkt, uint8_t *reason)
{
   if (pkt->type != NP_MSG_REJECT || pkt->payload_len != 1)
      return false;
   if (reason) *reason = pkt->payload[0];
   return true;
}

bool np_pack_start(np_packet_t *pkt, uint32_t session_id, uint32_t start_offset)
{
   return fill_header(pkt, NP_MSG_START, session_id, start_offset,
                      NP_SLOT_NONE, 0, NULL, 0);
}

bool np_pack_input(np_packet_t *pkt, uint32_t session_id, uint8_t slot,
                   uint32_t frame, uint32_t buttons, uint8_t generation,
                   uint8_t flags)
{
   uint8_t pl[NP_INPUT_PAYLOAD_SIZE];
   if (slot >= NP_MAX_PLAYERS)
      return false;
   put_u32(&pl[0], buttons);
   pl[4] = generation;
   return fill_header(pkt, NP_MSG_INPUT, session_id, frame, slot, flags,
                      pl, (uint16_t)sizeof(pl));
}

bool np_unpack_input(const np_packet_t *pkt, uint8_t *slot, uint32_t *frame,
                     uint32_t *buttons, uint8_t *generation, uint8_t *flags)
{
   if (pkt->type != NP_MSG_INPUT || pkt->payload_len != NP_INPUT_PAYLOAD_SIZE)
      return false;
   if (pkt->sender_slot == NP_SLOT_NONE || pkt->sender_slot >= NP_MAX_PLAYERS)
      return false;
   if (slot) *slot = pkt->sender_slot;
   if (frame) *frame = pkt->frame;
   if (buttons) *buttons = get_u32(pkt->payload);
   if (generation) *generation = pkt->payload[4];
   if (flags) *flags = pkt->flags;
   return true;
}

bool np_pack_ping(np_packet_t *pkt, uint32_t session_id, uint8_t slot,
                  uint32_t sender_frame)
{
   uint8_t pl[4];
   put_u32(pl, sender_frame);
   return fill_header(pkt, NP_MSG_PING, session_id, sender_frame, slot, 0,
                      pl, 4);
}

bool np_pack_pong(np_packet_t *pkt, uint32_t session_id, uint8_t slot,
                  uint32_t echoed_frame)
{
   uint8_t pl[4];
   put_u32(pl, echoed_frame);
   return fill_header(pkt, NP_MSG_PONG, session_id, echoed_frame, slot, 0,
                      pl, 4);
}

bool np_unpack_ping_frame(const np_packet_t *pkt, uint32_t *sender_frame)
{
   if ((pkt->type != NP_MSG_PING && pkt->type != NP_MSG_PONG) ||
       pkt->payload_len != 4)
      return false;
   if (sender_frame) *sender_frame = get_u32(pkt->payload);
   return true;
}

bool np_pack_sync(np_packet_t *pkt, uint32_t session_id, uint32_t host_frame,
                  const np_sync_slot_t slots[NP_MAX_PLAYERS])
{
   uint8_t pl[NP_SYNC_PAYLOAD_SIZE];
   if (slots == NULL)
      return false;
   put_u32(&pl[0], host_frame);
   for (int i = 0; i < NP_MAX_PLAYERS; ++i)
   {
      uint8_t *p = &pl[4 + i * 10];
      p[0] = slots[i].connected ? 1 : 0;
      p[1] = slots[i].generation;
      put_u32(&p[2], slots[i].last_input_frame);
      put_u32(&p[6], slots[i].peer_current_frame);
   }
   return fill_header(pkt, NP_MSG_SYNC, session_id, host_frame, NP_SLOT_NONE,
                      0, pl, (uint16_t)sizeof(pl));
}

bool np_unpack_sync(const np_packet_t *pkt, uint32_t *host_frame,
                    np_sync_slot_t slots[NP_MAX_PLAYERS])
{
   if (pkt->type != NP_MSG_SYNC || pkt->payload_len != NP_SYNC_PAYLOAD_SIZE)
      return false;
   if (host_frame) *host_frame = get_u32(&pkt->payload[0]);
   for (int i = 0; i < NP_MAX_PLAYERS; ++i)
   {
      const uint8_t *p = &pkt->payload[4 + i * 10];
      if (slots)
      {
         slots[i].connected = p[0];
         slots[i].generation = p[1];
         slots[i].last_input_frame = get_u32(&p[2]);
         slots[i].peer_current_frame = get_u32(&p[6]);
      }
   }
   return true;
}

bool np_pack_disconnect(np_packet_t *pkt, uint32_t session_id,
                        uint8_t slot, uint8_t reason, uint8_t generation)
{
   uint8_t pl[NP_DISCONNECT_PAYLOAD_SIZE];
   pl[0] = reason;
   pl[1] = generation;
   return fill_header(pkt, NP_MSG_DISCONNECT, session_id, 0, slot, 0,
                      pl, (uint16_t)sizeof(pl));
}

bool np_unpack_disconnect(const np_packet_t *pkt, uint8_t *reason,
                          uint8_t *generation)
{
   if (pkt->type != NP_MSG_DISCONNECT ||
       pkt->payload_len != NP_DISCONNECT_PAYLOAD_SIZE)
      return false;
   if (reason) *reason = pkt->payload[0];
   if (generation) *generation = pkt->payload[1];
   return true;
}

bool np_pack_degrade(np_packet_t *pkt, uint32_t session_id, uint8_t slot,
                     uint32_t frame, uint8_t generation)
{
   uint8_t pl[NP_DEGRADE_PAYLOAD_SIZE];
   if (slot >= NP_MAX_PLAYERS)
      return false;
   pl[0] = slot;
   put_u32(&pl[1], frame);
   pl[5] = generation;
   return fill_header(pkt, NP_MSG_DEGRADE, session_id, frame, slot, 0,
                      pl, (uint16_t)sizeof(pl));
}

bool np_unpack_degrade(const np_packet_t *pkt, uint8_t *slot, uint32_t *frame,
                       uint8_t *generation)
{
   if (pkt->type != NP_MSG_DEGRADE ||
       pkt->payload_len != NP_DEGRADE_PAYLOAD_SIZE)
      return false;
   uint8_t s = pkt->payload[0];
   if (s >= NP_MAX_PLAYERS)
      return false;
   if (slot) *slot = s;
   if (frame) *frame = get_u32(&pkt->payload[1]);
   if (generation) *generation = pkt->payload[5];
   return true;
}

bool np_pack_announce(np_packet_t *pkt, uint16_t host_port,
                      const uint8_t md5[16], uint32_t build_hash,
                      const char *session_name, uint8_t slots_used)
{
   uint8_t pl[NP_ANNOUNCE_PAYLOAD_SIZE];
   if (md5 == NULL)
      return false;
   put_name(&pl[0], NP_ANNOUNCE_NAME_SIZE, session_name);
   put_u16(&pl[NP_ANNOUNCE_NAME_SIZE], host_port);
   memcpy(&pl[NP_ANNOUNCE_NAME_SIZE + 2], md5, 16);
   put_u32(&pl[NP_ANNOUNCE_NAME_SIZE + 18], build_hash);
   pl[NP_ANNOUNCE_NAME_SIZE + 22] = NP_PROTOCOL_VERSION;
   pl[NP_ANNOUNCE_NAME_SIZE + 23] = slots_used;
   return fill_header(pkt, NP_MSG_ANNOUNCE, 0, 0, NP_SLOT_NONE, 0,
                      pl, (uint16_t)sizeof(pl));
}

bool np_unpack_announce(const np_packet_t *pkt, uint16_t *host_port,
                        uint8_t md5[16], uint32_t *build_hash,
                        char session_name[NP_ANNOUNCE_NAME_SIZE + 1],
                        uint8_t *slots_used, uint8_t *proto_version)
{
   if (pkt->type != NP_MSG_ANNOUNCE ||
       pkt->payload_len != NP_ANNOUNCE_PAYLOAD_SIZE)
      return false;
   if (session_name)
      get_name(&pkt->payload[0], NP_ANNOUNCE_NAME_SIZE, session_name,
               NP_ANNOUNCE_NAME_SIZE + 1);
   if (host_port) *host_port = get_u16(&pkt->payload[NP_ANNOUNCE_NAME_SIZE]);
   if (md5) memcpy(md5, &pkt->payload[NP_ANNOUNCE_NAME_SIZE + 2], 16);
   if (build_hash)
      *build_hash = get_u32(&pkt->payload[NP_ANNOUNCE_NAME_SIZE + 18]);
   if (proto_version) *proto_version = pkt->payload[NP_ANNOUNCE_NAME_SIZE + 22];
   if (slots_used) *slots_used = pkt->payload[NP_ANNOUNCE_NAME_SIZE + 23];
   return true;
}
