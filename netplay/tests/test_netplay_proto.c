/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64Plus-Next - tests/test_netplay_proto.c                         *
 *   Unit tests: netplay wire protocol encode/decode/validation.            *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "../netplay_proto.h"

static int g_run = 0, g_failed = 0;
static const char *g_test = "";

#define CHECK(cond, msg) do { g_run++; if (!(cond)) { g_failed++; \
   fprintf(stderr, "  FAIL [%s] %s (line %d): %s\n", g_test, #cond, __LINE__, msg); } } while (0)

#define RUN(fn) do { g_test = #fn; printf("[RUN ] %s\n", #fn); fn(); } while (0)

static void fill_md5(uint8_t m[16], uint8_t v) { memset(m, v, 16); }

/* --- CRC / utilities ---------------------------------------------------- */

static void test_crc16_known_vector(void)
{
   /* CRC-16/CCITT-FALSE("123456789") == 0x29B1 */
   const char *s = "123456789";
   uint16_t c = np_crc16((const uint8_t *)s, 9);
   CHECK(c == 0x29B1, "CRC-16/CCITT-FALSE check value");
   CHECK(np_crc16(NULL, 0) == 0xFFFF || np_crc16((const uint8_t *)"", 0) == 0xFFFF,
         "empty input -> init value");
}

static void test_build_hash_deterministic(void)
{
   uint32_t a = np_core_build_hash(" abc123", "mupen64plus_next");
   uint32_t b = np_core_build_hash(" abc123", "mupen64plus_next");
   uint32_t c = np_core_build_hash(" def456", "mupen64plus_next");
   uint32_t d = np_core_build_hash(" abc123", "other_core");
   CHECK(a == b, "same inputs -> same hash");
   CHECK(a != c, "different git version -> different hash");
   CHECK(a != d, "different core name -> different hash");
   CHECK(np_core_build_hash(NULL, NULL) != 0 || 1, "NULL inputs do not crash");
}

static void test_md5_hex_conversion(void)
{
   uint8_t raw[16];
   CHECK(np_md5_hex_to_raw("d41d8cd98f00b204e9800998ecf8427e", raw),
         "valid md5 hex accepted");
   CHECK(raw[0] == 0xd4 && raw[1] == 0x1d && raw[15] == 0x7e, "bytes correct");
   CHECK(!np_md5_hex_to_raw("nothex", raw), "invalid hex rejected");
   CHECK(!np_md5_hex_to_raw(NULL, raw), "NULL rejected");
   CHECK(!np_md5_hex_to_raw("d41d8cd98f00b204e9800998ecf8427", raw),
         "short hex rejected");
}

/* --- packet round trips --------------------------------------------------- */

static void roundtrip(np_packet_t *out, const np_packet_t *in)
{
   uint8_t buf[NP_MAX_PACKET];
   size_t len = 0;
   CHECK(np_packet_encode(in, buf, sizeof(buf), &len), "encode succeeds");
   CHECK(len <= NP_MAX_PACKET, "encoded size bounded");
   np_packet_t dec;
   memset(&dec, 0xAA, sizeof(dec));
   CHECK(np_packet_decode(buf, len, &dec), "decode succeeds");
   CHECK(dec.version == in->version, "version preserved");
   CHECK(dec.type == in->type, "type preserved");
   CHECK(dec.session_id == in->session_id, "session_id preserved");
   CHECK(dec.frame == in->frame, "frame preserved");
   CHECK(dec.sender_slot == in->sender_slot, "slot preserved");
   CHECK(dec.flags == in->flags, "flags preserved");
   CHECK(dec.payload_len == in->payload_len, "payload_len preserved");
   if (in->payload_len)
      CHECK(memcmp(dec.payload, in->payload, in->payload_len) == 0,
            "payload preserved");
   *out = dec;
}

static void test_packet_roundtrip_all_types(void)
{
   uint8_t md5[16];
   fill_md5(md5, 0xAB);
   np_packet_t p, d;

   np_pack_hello(&p, md5, 0x12345678, "phoneA");
   roundtrip(&d, &p);
   uint8_t md5b[16]; uint32_t buildb = 0; char nameb[NP_NAME_SIZE + 1];
   CHECK(np_unpack_hello(&d, md5b, &buildb, nameb), "hello unpack");
   CHECK(memcmp(md5, md5b, 16) == 0, "hello md5 preserved");
   CHECK(buildb == 0x12345678, "hello build preserved");
   CHECK(strcmp(nameb, "phoneA") == 0, "hello name preserved");

   uint8_t roster_gen[4] = { 0, 3, 1, 0 };
   np_pack_welcome(&p, 0xDEADBEEF, 2, 4, 4, 7, 0x06, roster_gen, md5, 0x12345678);
   roundtrip(&d, &p);
   uint8_t slot = 0, delay = 0, maxp = 0, gen = 0, rmask = 0, rgen[4] = {9,9,9,9};
   uint8_t md5c[16]; uint32_t buildc = 0;
   CHECK(np_unpack_welcome(&d, &slot, &delay, &maxp, &gen, &rmask, rgen, md5c, &buildc),
         "welcome unpack");
   CHECK(slot == 2 && delay == 4 && maxp == 4 && gen == 7, "welcome fields preserved");
   CHECK(rmask == 0x06 && rgen[1] == 3 && rgen[2] == 1, "welcome roster preserved");
   CHECK(memcmp(md5, md5c, 16) == 0 && buildc == 0x12345678, "welcome identity preserved");

   np_pack_reject(&p, 0xDEADBEEF, NP_REJECT_ROM_MISMATCH);
   roundtrip(&d, &p);
   uint8_t reason = 0;
   CHECK(np_unpack_reject(&d, &reason), "reject unpack");
   CHECK(reason == NP_REJECT_ROM_MISMATCH, "reject reason preserved");

   np_pack_start(&p, 0xDEADBEEF, 1234);
   roundtrip(&d, &p);
   CHECK(d.type == NP_MSG_START && d.frame == 1234, "start frame preserved");

   np_pack_input(&p, 0xDEADBEEF, 1, 777, 0x80010004u, 3, NP_INPUT_FLAG_RELAYED);
   roundtrip(&d, &p);
   uint8_t islot = 0; uint32_t iframe = 0, ibuttons = 0; uint8_t igen = 0, iflags = 0;
   CHECK(np_unpack_input(&d, &islot, &iframe, &ibuttons, &igen, &iflags), "input unpack");
   CHECK(islot == 1 && iframe == 777 && ibuttons == 0x80010004u &&
         igen == 3 && iflags == NP_INPUT_FLAG_RELAYED, "input fields preserved");

   /* DEGRADE roundtrip (v2) */
   np_pack_degrade(&p, 0xDEADBEEF, 2, 4242, 5);
   roundtrip(&d, &p);
   uint8_t dslot = 0, dgen = 0; uint32_t dframe = 0;
   CHECK(np_unpack_degrade(&d, &dslot, &dframe, &dgen), "degrade unpack");
   CHECK(dslot == 2 && dframe == 4242 && dgen == 5, "degrade fields preserved");

   np_pack_ping(&p, 0xDEADBEEF, 1, 42);
   roundtrip(&d, &p);
   uint32_t eframe = 0;
   CHECK(np_unpack_ping_frame(&d, &eframe) && eframe == 42, "ping frame preserved");
   np_pack_pong(&p, 0xDEADBEEF, 1, 42);
   roundtrip(&d, &p);
   CHECK(np_unpack_ping_frame(&d, &eframe) && eframe == 42, "pong frame preserved");

   np_sync_slot_t sync_slots[4] = {
      { 1, 0, 10, 100 }, { 1, 2, 20, 101 }, { 0, 0, 0, 0 }, { 1, 1, 30, 102 }
   };
   np_pack_sync(&p, 0xDEADBEEF, 99, sync_slots);
   roundtrip(&d, &p);
   np_sync_slot_t sync_slots2[4]; uint32_t hf = 0;
   memset(sync_slots2, 0xAA, sizeof(sync_slots2));
   CHECK(np_unpack_sync(&d, &hf, sync_slots2), "sync unpack");
   CHECK(hf == 99, "sync host frame preserved");
   {
      /* Field-wise compare: the struct has alignment padding that is not
       * part of the wire format. */
      bool ok = true;
      for (int i = 0; i < 4; ++i)
         ok = ok && sync_slots[i].connected == sync_slots2[i].connected &&
              sync_slots[i].generation == sync_slots2[i].generation &&
              sync_slots[i].last_input_frame == sync_slots2[i].last_input_frame &&
              sync_slots[i].peer_current_frame == sync_slots2[i].peer_current_frame;
      CHECK(ok, "sync slot data preserved");
   }

   np_pack_disconnect(&p, 0xDEADBEEF, 2, NP_DISC_USER, 9);
   roundtrip(&d, &p);
   uint8_t dreason = 0, dgen2 = 0;
   CHECK(np_unpack_disconnect(&d, &dreason, &dgen2) && dreason == NP_DISC_USER &&
         dgen2 == 9, "disconnect preserved");

   np_pack_announce(&p, 29876, md5, 0x12345678, "Living Room Session", 2);
   roundtrip(&d, &p);
   uint16_t port = 0; uint8_t amd5[16], slots = 0, proto = 0;
   char aname[NP_ANNOUNCE_NAME_SIZE + 1];
   CHECK(np_unpack_announce(&d, &port, amd5, &buildb, aname, &slots, &proto),
         "announce unpack");
   CHECK(port == 29876 && slots == 2 && proto == NP_PROTOCOL_VERSION,
         "announce fields preserved");
   CHECK(strcmp(aname, "Living Room Session") == 0, "announce name preserved");
   CHECK(memcmp(md5, amd5, 16) == 0, "announce md5 preserved");
}

/* --- validation / adversarial input --------------------------------------- */

static void test_decode_rejects_garbage(void)
{
   uint8_t buf[NP_MAX_PACKET];
   size_t len = 0;
   np_packet_t p;
   np_pack_input(&p, 7, 1, 100, 0x1234, 0, 0);
   CHECK(np_packet_encode(&p, buf, sizeof(buf), &len), "encode ok");

   np_packet_t out;

   /* truncated */
   CHECK(!np_packet_decode(buf, len - 1, &out), "truncated rejected");
   /* too short */
   CHECK(!np_packet_decode(buf, 4, &out), "too-short rejected");
   /* bad version */
   uint8_t b2[NP_MAX_PACKET]; memcpy(b2, buf, len); b2[0] = 99;
   CHECK(!np_packet_decode(b2, len, &out), "bad version rejected");
   /* corrupted payload bit -> CRC mismatch */
   memcpy(b2, buf, len); b2[NP_HEADER_SIZE] ^= 0x01;
   CHECK(!np_packet_decode(b2, len, &out), "corrupted payload rejected (CRC)");
   /* corrupted header bit -> CRC mismatch */
   memcpy(b2, buf, len); b2[6] ^= 0x01;
   CHECK(!np_packet_decode(b2, len, &out), "corrupted header rejected (CRC)");
   /* oversized payload_len field */
   memcpy(b2, buf, len); b2[12] = 0xFF; b2[13] = 0xFF;
   CHECK(!np_packet_decode(b2, len, &out), "oversized payload_len rejected");
   /* invalid sender slot (4) */
   memcpy(b2, buf, len); b2[10] = 4;
   {
      /* fix CRC so only the slot check can fail */
      uint16_t crc = np_crc16(b2, NP_HEADER_SIZE + NP_INPUT_PAYLOAD_SIZE);
      b2[NP_HEADER_SIZE + NP_INPUT_PAYLOAD_SIZE] = (uint8_t)(crc >> 8);
      b2[NP_HEADER_SIZE + NP_INPUT_PAYLOAD_SIZE + 1] = (uint8_t)(crc & 0xFF);
   }
   CHECK(!np_packet_decode(b2, len, &out), "invalid sender slot rejected");
   /* length mismatch (extra trailing byte) */
   CHECK(!np_packet_decode(buf, len + 1, &out), "length mismatch rejected");
   /* NULL args */
   CHECK(!np_packet_decode(NULL, len, &out), "NULL buf rejected");
   CHECK(!np_packet_decode(buf, len, NULL), "NULL out rejected");
}

static void test_encode_rejects_invalid(void)
{
   uint8_t buf[NP_MAX_PACKET];
   size_t len = 0;
   np_packet_t p;
   np_pack_input(&p, 7, 1, 100, 0x1234, 0, 0);

   CHECK(!np_packet_encode(&p, buf, 8, &len), "tiny buffer rejected");

   np_packet_t bad = p;
   bad.sender_slot = 9;
   CHECK(!np_packet_encode(&bad, buf, sizeof(buf), &len), "slot>3 rejected");

   bad = p;
   bad.payload_len = NP_MAX_PAYLOAD + 1;
   CHECK(!np_packet_encode(&bad, buf, sizeof(buf), &len), "oversized payload rejected");
}

static void test_unpack_type_mismatches(void)
{
   uint8_t md5[16]; fill_md5(md5, 1);
   np_packet_t p, d;
   uint8_t buf[NP_MAX_PACKET]; size_t len = 0;
   uint8_t slot = 0, gen = 0, flags = 0;
   uint32_t frame = 0, buttons = 0;

   /* hello payload presented as input must fail input unpack */
   np_pack_hello(&p, md5, 1, "x");
   np_packet_encode(&p, buf, sizeof(buf), &len);
   np_packet_decode(buf, len, &d);
   CHECK(!np_unpack_input(&d, &slot, &frame, &buttons, &gen, &flags),
         "hello!=input unpack fails");

   /* input with bad slot (NONE) must fail */
   np_pack_input(&p, 1, 2, 5, 0xFF, 0, 0);
   np_packet_encode(&p, buf, sizeof(buf), &len);
   np_packet_decode(buf, len, &d);
   d.sender_slot = NP_SLOT_NONE;
   CHECK(!np_unpack_input(&d, &slot, &frame, &buttons, &gen, &flags),
         "slot NONE input unpack fails");

   /* welcome with invalid slot byte must fail */
   {
      uint8_t rg[4] = {0};
      np_pack_welcome(&p, 1, 1, 3, 4, 0, 0, rg, md5, 2);
   }
   np_packet_encode(&p, buf, sizeof(buf), &len);
   np_packet_decode(buf, len, &d);
   d.payload[0] = 7; /* corrupt slot to 7 (>= NP_MAX_PLAYERS) */
   {
      uint8_t wslot = 0, wdelay = 0, wmaxp = 0, wgen = 0, wmask = 0, wrG[4], wmd5[16];
      uint32_t wbuild = 0;
      CHECK(!np_unpack_welcome(&d, &wslot, &wdelay, &wmaxp, &wgen, &wmask, wrG, wmd5, &wbuild),
            "welcome slot>=4 fails");
   }

   /* degrade with invalid slot must fail */
   np_pack_degrade(&p, 1, 1, 5, 0);
   np_packet_encode(&p, buf, sizeof(buf), &len);
   np_packet_decode(buf, len, &d);
   d.payload[0] = 6; /* corrupt slot */
   {
      uint8_t dslot = 0, dgen = 0; uint32_t dframe = 0;
      CHECK(!np_unpack_degrade(&d, &dslot, &dframe, &dgen),
            "degrade slot>=4 fails");
   }
}

static void test_names(void)
{
   CHECK(strcmp(np_msg_name(NP_MSG_INPUT), "INPUT") == 0, "msg name input");
   CHECK(strcmp(np_msg_name(0x7F), "UNKNOWN") == 0, "msg name unknown");
   CHECK(strcmp(np_reject_name(NP_REJECT_ROM_MISMATCH), "ROM mismatch") == 0,
         "reject name rom");
   CHECK(strlen(np_reject_name(200)) > 0, "reject name bounded for unknown");
}

int main(void)
{
   printf("=== netplay protocol unit tests ===\n");
   RUN(test_crc16_known_vector);
   RUN(test_build_hash_deterministic);
   RUN(test_md5_hex_conversion);
   RUN(test_packet_roundtrip_all_types);
   RUN(test_decode_rejects_garbage);
   RUN(test_encode_rejects_invalid);
   RUN(test_unpack_type_mismatches);
   RUN(test_names);
   printf("\n=== %d checks, %d failed ===\n", g_run, g_failed);
   printf(g_failed ? "TESTS FAILED\n" : "ALL TESTS PASSED\n");
   return g_failed ? 1 : 0;
}
