// SPDX-License-Identifier: MIT
// S556 round F1 (mesh core): permanent host tests for the fixes in this round.
//   A-B9 + B-2  seen-ring fingerprint = payload_type [|| path_len for TRACE] || payload, and a returned TRACE
//               is therefore NOT dropped as our own echo before rptrlink::onTrace / the Nodes trace handler.
//   A-B1        a verified advert that is not NEWER than the stored remote_ts changes nothing (replay rule).
//   B-6         the Nodes-menu Trace deadline follows the Ping's per-entry rule (10 s + 2 s/entry, cap 30 s).
//   A-B3        TRANSPORT_FLOOD is a flood (upstream Packet::isRouteFlood, Packet.h:64).
//   A-B4        the reciprocal DIRECT path return frame + the "flood arrival only" trigger rule.
//   A-B7        a discarded queued advert clears `in_flight` without losing the 5 s gap.
//   A-B8        a failed channel send has a visible line ("(not sent)") and a plain notice.
//   A-B6 + F1b  the split unsent/unconfirmed counts and the goodbye wording (joined line, 99 cap).
//   A-I2        DM flood frames, flood ACKs and PATH returns take the configured Path hash size.
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "advert_rule.h"
#include "dm_send.h"
#include "mc_crypto.h"
#include "mc_dm.h"
#include "mc_identity.h"
#include "mc_store.h"
#include "mc_wire.h"
#include "msg_outbox.h"
#include "node_ops.h"
#include "node_table.h"
#include "tx_queue.h"

namespace {

int g_checks   = 0;
int g_failures = 0;

#define CHECK(cond)                                                       \
  do {                                                                    \
    ++g_checks;                                                           \
    if (!(cond)) {                                                        \
      printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);              \
      ++g_failures;                                                       \
      return;                                                             \
    }                                                                     \
  } while (0)

#define CHECK_EQ(got, want)                                                          \
  do {                                                                               \
    ++g_checks;                                                                      \
    const long g_ = static_cast<long>(got);                                          \
    const long w_ = static_cast<long>(want);                                         \
    if (g_ != w_) {                                                                  \
      printf("FAIL %s:%d  %s == %s (got %ld, want %ld)\n", __FILE__, __LINE__,        \
             #got, #want, g_, w_);                                                   \
      ++g_failures;                                                                  \
      return;                                                                        \
    }                                                                                \
  } while (0)

#define CHECK_STR(got, want)                                                        \
  do {                                                                              \
    ++g_checks;                                                                     \
    if (strcmp((got), (want)) != 0) {                                               \
      printf("FAIL %s:%d  \"%s\" == \"%s\"\n", __FILE__, __LINE__, (got), (want));  \
      ++g_failures;                                                                 \
      return;                                                                       \
    }                                                                               \
  } while (0)

uint32_t expectedFp(const uint8_t* data, size_t len) {
  uint8_t full[32];
  meshcore::sha256(data, len, full);
  return (uint32_t)full[0] | ((uint32_t)full[1] << 8) | ((uint32_t)full[2] << 16) |
         ((uint32_t)full[3] << 24);
}

// ---- A-B9 + B-2: the fingerprint follows Packet::calculatePacketHash (Packet.cpp:41-50) -----------------------
void testFingerprintAndTraceSeenRing() {
  static uint8_t pl[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  meshcore::View ack;
  ack.header      = (uint8_t)((0x03u << 2) | meshcore::kRouteDirect);   // PAYLOAD_TYPE_ACK
  ack.payload     = pl;
  ack.payload_len = sizeof(pl);
  meshcore::View txt;
  txt.header      = (uint8_t)((0x02u << 2) | meshcore::kRouteDirect);   // PAYLOAD_TYPE_TXT_MSG
  txt.payload     = pl;
  txt.payload_len = sizeof(pl);

  // A-B9: different payload types with identical bytes must not share a fingerprint.
  CHECK(meshcore::frameFingerprint(ack) != meshcore::frameFingerprint(txt));

  // Exact upstream form: sha256(payload_type || payload)[0..3], little-endian.
  uint8_t buf[9];
  buf[0] = 0x03;
  memcpy(&buf[1], pl, sizeof(pl));
  CHECK_EQ(meshcore::frameFingerprint(ack), expectedFp(buf, sizeof(buf)));

  // A non-TRACE frame keeps the same fingerprint when a repeater appends path bytes (the DM echo rule).
  uint8_t path[2] = {0x7E, 0x3C};
  meshcore::View echo = txt;
  echo.path_len   = 0x41;
  echo.hash_count = 1;
  echo.hash_size  = 2;
  echo.path       = path;
  echo.path_bytes = 2;
  CHECK_EQ(meshcore::frameFingerprint(echo), meshcore::frameFingerprint(txt));

  // B-2: an out-and-back TRACE. Sent frame: header path_len 0, payload tag|auth|flags|2-byte hashes.
  static uint8_t hashes[6] = {0xA1, 0xB2, 0x99, 0x00, 0xA1, 0xB2};
  uint8_t        sent[64];
  const uint32_t tag = 0x11223344u;
  const size_t   sent_len = om::ops::buildTraceFrame(tag, 0, 2, hashes, 6, sent, sizeof(sent));
  CHECK(sent_len == 2 + 9 + 6);
  meshcore::View sv;
  CHECK(meshcore::decode(sent, sent_len, &sv));
  const uint32_t sent_fp = meshcore::frameFingerprint(sv);

  // TRACE hashes type || path_len || payload (Packet.cpp:43-47).
  uint8_t tbuf[1 + 1 + 15];
  tbuf[0] = meshcore::kTypeTrace;
  tbuf[1] = 0;
  memcpy(&tbuf[2], sv.payload, sv.payload_len);
  CHECK_EQ(sent_fp, expectedFp(tbuf, sizeof(tbuf)));

  // A repeater returns the SAME payload with three SNR bytes in the header path (one per entry).
  uint8_t back[128] = {};
  back[0] = sent[0];
  back[1] = 3;
  back[2] = 28;
  back[3] = 32;
  back[4] = 24;
  memcpy(&back[5], &sent[2], sent_len - 2);
  meshcore::View bv;
  CHECK(meshcore::decode(back, sent_len + 3, &bv));
  const uint32_t back_fp = meshcore::frameFingerprint(bv);
  CHECK(back_fp != sent_fp);   // B-2: the old payload-only hash was identical here

  // What queueFrame -> markOwnFrame does before the trace leaves, then what onPacket's seen check does on RX.
  meshcore::SeenRing ring;
  ring.noteOurs(sent_fp);
  bool ours = true;
  CHECK(!ring.seen(back_fp, &ours));   // passes to rptrlink::onTrace / the Nodes trace handler
  CHECK(!ours);

  // A second copy of the returned trace is a peer duplicate (not our echo) and is dropped.
  bool ours2 = false;
  CHECK(ring.seen(back_fp, &ours2));
  CHECK(!ours2);

  // And an exact echo of our transmitted frame is still recognised as our own.
  bool ours3 = false;
  CHECK(ring.seen(sent_fp, &ours3));
  CHECK(ours3);
}

// ---- A-B1: replay / delayed advert changes nothing; a new key is always inserted -------------------------------
void testAdvertReplayRule() {
  om::mc::ContactStore s;
  uint8_t             pub[32];
  for (int i = 0; i < 32; ++i) pub[i] = (uint8_t)(0x10 + i);

  const int a = om::mc::advertInArchive(s, om::mc::HeardToRadio::Off, pub, "NewName", 1, 2, 2000u, 1000u, -50,
                                        -100, true, 46000000, 14000000, om::mc::kMaxRadio, true, -80);
  CHECK(a >= 0);
  // Stale advert (ts 1000 < 2000): same row index, but not ONE field may move (BaseChatMesh.cpp:131-137).
  const int b = om::mc::advertInArchive(s, om::mc::HeardToRadio::Off, pub, "OldName", 1, 4, 1000u, 900u, -90,
                                        -200, true, 45000000, 13000000, om::mc::kMaxRadio, true, -95);
  CHECK_EQ(b, a);
  CHECK_EQ(s.count, 1);
  CHECK_STR(s.c[a].name, "NewName");
  CHECK_EQ(s.c[a].remote_ts, 2000u);
  CHECK_EQ(s.c[a].heard_at, 1000u);
  CHECK_EQ(s.c[a].path_len, 2);
  CHECK_EQ(s.c[a].lat_e6, 46000000);
  CHECK_EQ(s.c[a].lon_e6, 14000000);
  CHECK_EQ(s.c[a].rssi, -50);
  CHECK_EQ(s.c[a].snr_x10, -100);
  CHECK_EQ(s.c[a].signal_dbm, -80);

  // An EQUAL timestamp is also a replay (`timestamp <= last_advert_timestamp`).
  const int c = om::mc::advertInArchive(s, om::mc::HeardToRadio::Off, pub, "SameTs", 1, 0, 2000u, 1100u, -40,
                                        -80, false, 0, 0, om::mc::kMaxRadio, true, -70);
  CHECK_EQ(c, a);
  CHECK_STR(s.c[a].name, "NewName");
  CHECK_EQ(s.c[a].heard_at, 1000u);

  // A strictly newer advert refreshes as before.
  const int d = om::mc::advertInArchive(s, om::mc::HeardToRadio::Off, pub, "NewerName", 1, 4, 3000u, 1200u, -60,
                                        -140, true, 47000000, 15000000, om::mc::kMaxRadio, true, -75);
  CHECK_EQ(d, a);
  CHECK_STR(s.c[a].name, "NewerName");
  CHECK_EQ(s.c[a].remote_ts, 3000u);
  CHECK_EQ(s.c[a].heard_at, 1200u);
  CHECK_EQ(s.c[a].lat_e6, 47000000);

  // The INSERT path stays unconditional: a new key with an old timestamp gets its own row.
  uint8_t pub2[32];
  for (int i = 0; i < 32; ++i) pub2[i] = (uint8_t)(0x80 + i);
  const int e = om::mc::advertInArchive(s, om::mc::HeardToRadio::Off, pub2, "Second", 1, 0, 100u, 100u, 0, 0);
  CHECK(e >= 0);
  CHECK_EQ(s.count, 2);
  CHECK_STR(s.c[e].name, "Second");
  CHECK_EQ(s.c[e].remote_ts, 100u);

  // The predicate the device asks BEFORE recording a clock sample.
  CHECK(om::mc::contactAdvertNewer(s, pub, 3001u));
  CHECK(!om::mc::contactAdvertNewer(s, pub, 3000u));
  CHECK(!om::mc::contactAdvertNewer(s, pub, 2999u));
  CHECK(om::mc::contactAdvertNewer(s, pub2, 101u));
  CHECK(!om::mc::contactAdvertNewer(s, pub2, 100u));
  uint8_t unknown[32];
  memset(unknown, 0xEE, sizeof(unknown));
  CHECK(om::mc::contactAdvertNewer(s, unknown, 0u));   // insert path
}

// ---- B-6: Nodes-menu Trace deadline grows with the out-and-back path -----------------------------------------
void testTraceDeadlineGrows() {
  CHECK_EQ(om::ops::kTraceTimeoutMs, 12000);   // the 1-entry (direct neighbour) value
  CHECK_EQ(om::ops::traceTimeoutForEntries(0), 10000);
  CHECK_EQ(om::ops::traceTimeoutForEntries(1), 12000);
  CHECK_EQ(om::ops::traceTimeoutForEntries(3), 16000);   // 1 relay: 3 entries
  CHECK_EQ(om::ops::traceTimeoutForEntries(7), 24000);   // 3 relays: 7 entries
  CHECK_EQ(om::ops::traceTimeoutForEntries(11), 30000);  // 5 relays: 32 s capped at 30 s
  CHECK_EQ(om::ops::traceTimeoutForEntries(40), 30000);

  om::ops::TraceJob j;
  om::ops::traceStarted(j, "RPT-Kamera", 1000, 7);
  CHECK(j.pending);
  CHECK_EQ(j.deadline_ms, 1000 + 24000);
  om::ops::traceTick(j, 1000 + 24000 - 1);
  CHECK(j.pending);
  om::ops::traceTick(j, 1000 + 24000);
  CHECK(!j.pending);

  // The old call shape (no entries) is still the 12 s 1-entry deadline.
  om::ops::traceStarted(j, "RPT-Kamera", 0);
  CHECK_EQ(j.deadline_ms, 12000);
  om::ops::traceCancel(j);
  CHECK(!j.pending);
}

// ---- A-B3 / A-B4: flood predicate and the "flood arrival only" return-path rule -------------------------------
void testRouteFloodAndReturnTrigger() {
  meshcore::View f;
  f.header = (uint8_t)((0x02u << 2) | meshcore::kRouteFlood);
  CHECK(f.isRouteFlood());
  meshcore::View tf;
  tf.header = (uint8_t)((0x02u << 2) | meshcore::kRouteTransportFlood);
  CHECK(tf.isRouteFlood());   // upstream Packet.h:64 includes TRANSPORT_FLOOD
  meshcore::View d;
  d.header = (uint8_t)((0x02u << 2) | meshcore::kRouteDirect);
  CHECK(!d.isRouteFlood());
  meshcore::View td;
  td.header = (uint8_t)((0x02u << 2) | 0x03u);   // ROUTE_TYPE_TRANSPORT_DIRECT
  CHECK(!td.isRouteFlood());

  CHECK(meshcore::dmWantsReturnPath(true, true));
  CHECK(!meshcore::dmWantsReturnPath(false, true));    // a DIRECT return never triggers another: no ping-pong
  CHECK(!meshcore::dmWantsReturnPath(true, false));    // no stored route -> nothing to send direct to
  CHECK(!meshcore::dmWantsReturnPath(false, false));
}

// ---- A-I2 + A-B4: DM flood hash size, reciprocal DIRECT path return frame, ACK peer key -----------------------
void testDmHashSettingAndDirectPathReturn() {
  meshcore::Identity self;
  memset(&self, 0, sizeof(self));
  for (int i = 0; i < 32; ++i) self.pub[i] = (uint8_t)(0x40 + i);
  uint8_t peer[32];
  for (int i = 0; i < 32; ++i) peer[i] = (uint8_t)(0x80 + i);
  uint8_t secret[meshcore::kSecretBytes];
  memset(secret, 0x5a, sizeof(secret));

  // A-I2: dmCompose's FLOOD header uses the configured Path hash size; DIRECT keeps out_path_len.
  meshcore::DmComposed c;
  CHECK(meshcore::dmCompose(self, peer, secret, 1750000000u, 0, "hi", nullptr, 0, &c));
  CHECK_EQ(c.frame[1], 0x40);   // default 2-byte
  CHECK(meshcore::dmCompose(self, peer, secret, 1750000000u, 0, "hi", nullptr, 0, &c, 1));
  CHECK_EQ(c.frame[1], 0x00);
  CHECK(meshcore::dmCompose(self, peer, secret, 1750000000u, 0, "hi", nullptr, 0, &c, 3));
  CHECK_EQ(c.frame[1], 0x80);
  CHECK(!meshcore::dmCompose(self, peer, secret, 1750000000u, 0, "hi", nullptr, 0, &c, 0));
  CHECK(!meshcore::dmCompose(self, peer, secret, 1750000000u, 0, "hi", nullptr, 0, &c, 4));

  uint8_t direct_path[2] = {0x12, 0x34};
  CHECK(meshcore::dmCompose(self, peer, secret, 1750000000u, 0, "hi", direct_path, 0x41, &c, 3));
  CHECK_EQ(c.frame[1], 0x41);   // direct frame keeps the stored path_len byte

  // A-I2: a flood ACK's fresh flood header uses the setting too.
  uint8_t ack[6] = {1, 2, 3, 4, 5, 6};
  uint8_t fr[256];
  size_t  n = meshcore::dmBuildAck(nullptr, 0, ack, fr, sizeof(fr), 6, 1);
  CHECK_EQ(n, 2 + 6);
  CHECK_EQ(fr[0], (uint8_t)((meshcore::kTypeAck << 2) | meshcore::kRouteFlood));
  CHECK_EQ(fr[1], 0x00);
  CHECK(meshcore::dmBuildAck(nullptr, 0, ack, fr, sizeof(fr), 6, 3) > 0);
  CHECK_EQ(fr[1], 0x80);
  CHECK_EQ(meshcore::dmBuildAck(nullptr, 0, ack, fr, sizeof(fr), 6, 0), 0);
  CHECK_EQ(meshcore::dmBuildAck(nullptr, 0, ack, fr, sizeof(fr), 6, 4), 0);

  // A-I2: a flooded PATH return's fresh flood header uses the setting.
  uint8_t arrived_payload[8] = {0xAA, 0xBB, 0xCC, 0xDD, 1, 2, 3, 4};
  uint8_t arrived_frame[2 + 4 + 8];
  arrived_frame[0] = (uint8_t)((meshcore::kTypePath << 2) | meshcore::kRouteFlood);
  arrived_frame[1] = 0x42;
  arrived_frame[2] = 0x12;
  arrived_frame[3] = 0x34;
  arrived_frame[4] = 0x56;
  arrived_frame[5] = 0x78;
  memcpy(&arrived_frame[6], arrived_payload, sizeof(arrived_payload));
  meshcore::View arrived;
  CHECK(meshcore::decode(arrived_frame, sizeof(arrived_frame), &arrived));
  n = meshcore::dmBuildPathReturn(arrived, peer[0], self.pub, secret, ack, fr, sizeof(fr), 6, 1);
  CHECK(n > 0);
  CHECK_EQ(fr[0], (uint8_t)((meshcore::kTypePath << 2) | meshcore::kRouteFlood));
  CHECK_EQ(fr[1], 0x00);
  CHECK_EQ(fr[2], peer[0]);
  CHECK_EQ(fr[3], self.pub[0]);
  CHECK(meshcore::dmBuildPathReturn(arrived, peer[0], self.pub, secret, ack, fr, sizeof(fr), 6, 3) > 0);
  CHECK_EQ(fr[1], 0x80);
  CHECK_EQ(meshcore::dmBuildPathReturn(arrived, peer[0], self.pub, secret, ack, fr, sizeof(fr), 6, 4), 0);

  // A-B4: the reciprocal DIRECT path return. Our stored route to the peer is the reverse of the arriving
  // flood path; the payload carries the ARRIVING header path (what the peer can use to reach us) + 0xFF + 4 rnd.
  uint8_t route[4] = {0x56, 0x78, 0x12, 0x34};   // two 2-byte hops, path_len 0x42
  uint8_t rnd[4]   = {9, 8, 7, 6};
  n = meshcore::dmBuildDirectPathReturn(route, 0x42, peer[0], self.pub, secret, arrived, rnd, fr, sizeof(fr));
  CHECK(n > 0);
  CHECK_EQ(fr[0], (uint8_t)((meshcore::kTypePath << 2) | meshcore::kRouteDirect));
  CHECK_EQ(fr[1], 0x42);
  CHECK_EQ(memcmp(&fr[2], route, 4), 0);
  CHECK_EQ(fr[6], peer[0]);       // payload dest hash = peer
  CHECK_EQ(fr[7], self.pub[0]);   // payload src hash = us
  uint8_t plain[meshcore::kMaxPayload];
  const size_t pn = meshcore::openPayload(secret, plain, sizeof(plain), &fr[8], n - 8);
  CHECK_EQ(pn, 16);   // 1 + 4 + 1 + 4 = 10 bytes, zero-padded to one 16-byte block
  CHECK_EQ(plain[0], 0x42);
  CHECK_EQ(memcmp(&plain[1], &arrived_frame[2], 4), 0);   // the arriving PATH's header path
  CHECK_EQ(plain[5], 0xFF);                               // createPathReturn's dummy payload type
  CHECK_EQ(memcmp(&plain[6], rnd, 4), 0);

  // A zero-hop route (direct neighbour) is valid: path_len 0, count 0, empty frame path.
  n = meshcore::dmBuildDirectPathReturn(nullptr, 0x00, peer[0], self.pub, secret, arrived, rnd, fr, sizeof(fr));
  CHECK(n > 0);
  CHECK_EQ(fr[0], (uint8_t)((meshcore::kTypePath << 2) | meshcore::kRouteDirect));
  CHECK_EQ(fr[1], 0x00);
  CHECK_EQ(fr[2], peer[0]);
  CHECK_EQ(fr[3], self.pub[0]);

  CHECK_EQ(meshcore::dmBuildDirectPathReturn(nullptr, 0x42, peer[0], self.pub, secret, arrived, rnd, fr,
                                             sizeof(fr)),
           0);
  CHECK_EQ(meshcore::dmBuildDirectPathReturn(route, 0xFF, peer[0], self.pub, secret, arrived, rnd, fr,
                                             sizeof(fr)),
           0);

  // A-B4 support: dmPendingAck gives the matched peer key back and dmPendingCount tracks the table.
  meshcore::DmPendingTable pt;
  uint8_t                  p1[32], p2[32];
  memset(p1, 0x11, sizeof(p1));
  memset(p2, 0x22, sizeof(p2));
  uint8_t a1[4] = {1, 2, 3, 4}, a2[4] = {5, 6, 7, 8};
  CHECK(meshcore::dmPendingBegin(pt, p1, 10, a1, 1000, true, 0));
  CHECK(meshcore::dmPendingBegin(pt, p2, 11, a2, 1000, false, 0));
  CHECK_EQ(meshcore::dmPendingCount(pt), 2);
  uint8_t  got_peer[32] = {};
  uint32_t msg_id       = 0;
  CHECK(meshcore::dmPendingAck(pt, a2, &msg_id, got_peer));
  CHECK_EQ(msg_id, 11);
  CHECK_EQ(memcmp(got_peer, p2, 32), 0);
  CHECK_EQ(meshcore::dmPendingCount(pt), 1);
  CHECK(!meshcore::dmPendingAck(pt, a2, &msg_id, got_peer));   // repeat does not match again
}

// ---- A-B7: cancelling a queued advert clears only in_flight ----------------------------------------------------
void testAdvertCancel() {
  om::mc::AdvertGate g;
  CHECK(!om::mc::advertCancel(g));   // nothing in flight -> false
  om::mc::advertQueued(g);
  om::mc::advertResolved(g, 1000, true);   // really transmitted at t = 1000
  CHECK(g.ever_sent);
  CHECK_EQ(g.last_tx_ms, 1000);

  // A second advert is queued (say, the schedule) and then dropped by Stop/quiesce.
  om::mc::advertQueued(g);
  CHECK(g.in_flight);
  CHECK(om::mc::advertRequest(g, 30000).verdict == om::mc::AdvertVerdict::Busy);   // stuck without the fix
  CHECK(om::mc::advertCancel(g));
  CHECK(!g.in_flight);
  CHECK(g.ever_sent);                     // the 5 s gap bookkeeping survives
  CHECK_EQ(g.last_tx_ms, 1000);
  CHECK(om::mc::advertRequest(g, 30000).verdict == om::mc::AdvertVerdict::Send);   // no longer stuck
  CHECK(om::mc::advertRequest(g, 1200).verdict == om::mc::AdvertVerdict::Wait);    // gap still honest
  CHECK(!om::mc::advertCancel(g));
}

// ---- A-B8: failed channel line text and notice -----------------------------------------------------------------
void testFailedChannelHelpers() {
  char line[160];
  om::mc::channelFailedLineText(line, sizeof(line), "hello");
  CHECK_STR(line, "hello (not sent)");
  om::mc::channelFailedLineText(line, sizeof(line), "[2/4] part two");
  CHECK_STR(line, "[2/4] part two (not sent)");

  char notice[40];
  om::mc::channelFailedNoticeText(notice, sizeof(notice), "hello");
  CHECK_STR(notice, "Message NOT sent");
  om::mc::channelFailedNoticeText(notice, sizeof(notice), "[2/4] part two");
  CHECK_STR(notice, "Part 2/4 not sent");
  om::mc::channelFailedNoticeText(notice, sizeof(notice), "[1/6] x");
  CHECK_STR(notice, "Part 1/6 not sent");
  om::mc::channelFailedNoticeText(notice, sizeof(notice), "[9/2] weird");
  CHECK_STR(notice, "Message NOT sent");
  om::mc::channelFailedNoticeText(notice, sizeof(notice), "[0/2] weird");
  CHECK_STR(notice, "Message NOT sent");
  om::mc::channelFailedNoticeText(notice, sizeof(notice), "[");
  CHECK_STR(notice, "Message NOT sent");

  // The marker must never overflow a small buffer, and a long text is cut before the marker.
  char small[8];
  om::mc::channelFailedLineText(small, sizeof(small), "abcdefghij");
  CHECK_EQ(strlen(small), 7);
  char longtext[200];
  memset(longtext, 'x', sizeof(longtext));
  longtext[sizeof(longtext) - 1] = '\0';
  om::mc::channelFailedLineText(line, sizeof(line), longtext);
  CHECK_EQ(strlen(line), sizeof(line) - 1);
  CHECK_STR(line + (sizeof(line) - 1 - 11), " (not sent)");
}

// ---- A-B6 / F1b: split unsent counts and the goodbye wording ---------------------------------------------------
bool fakePushAll(void*, bool, uint8_t, const uint8_t*, const char*) { return true; }

void testUnsentMessageHelpers() {
  // S556 F7-4: "not sent yet" counts channel MESSAGES: singles in the TX queue + a draining split outbox
  // ONCE (never its parts). A DM outbox belongs to the DM count, not to channel messages.
  om::mc::Outbox idle;
  CHECK_EQ(om::mc::unsentMessageCount(1, 0, idle), 1);
  CHECK_EQ(om::mc::unsentMessageCount(2, 0, idle), 2);
  CHECK_EQ(om::mc::unsentMessageCount(0, 0, idle), 0);
  CHECK_EQ(om::mc::unsentMessageCount(-3, -1, idle), 0);
  // Even several queued split parts are ONE message.
  CHECK_EQ(om::mc::unsentMessageCount(0, 2, idle), 1);
  CHECK_EQ(om::mc::unsentMessageCount(2, 3, idle), 3);   // 2 single messages + one split message
  CHECK_EQ(om::mc::unconfirmedDmCount(0, idle), 0);
  CHECK_EQ(om::mc::unconfirmedDmCount(1, idle), 1);
  CHECK_EQ(om::mc::unconfirmedDmCount(4, idle), 4);
  CHECK_EQ(om::mc::unconfirmedDmCount(-2, idle), 0);

  char msg[64];
  om::mc::unsentMessageText(msg, sizeof(msg), 0, 0);
  CHECK_STR(msg, "");
  om::mc::unsentMessageText(msg, sizeof(msg), 1, 0);
  CHECK_STR(msg, "1 message not sent yet");
  om::mc::unsentMessageText(msg, sizeof(msg), 2, 0);
  CHECK_STR(msg, "2 messages not sent yet");

  // S556 F1b: a pending DM is "not confirmed yet", whether or not its first attempt already went out.
  om::mc::unsentMessageText(msg, sizeof(msg), 0, 1);
  CHECK_STR(msg, "1 DM not confirmed yet");
  om::mc::unsentMessageText(msg, sizeof(msg), 0, 2);
  CHECK_STR(msg, "2 DMs not confirmed yet");

  // Both facts on one line, joined with ", " (no em dash).
  om::mc::unsentMessageText(msg, sizeof(msg), 1, 1);
  CHECK_STR(msg, "1 message not sent yet, 1 DM not confirmed yet");
  om::mc::unsentMessageText(msg, sizeof(msg), 2, 3);
  CHECK_STR(msg, "2 messages not sent yet, 3 DMs not confirmed yet");

  // Each count is capped at 99, alone and joined.
  om::mc::unsentMessageText(msg, sizeof(msg), 120, 0);
  CHECK_STR(msg, "99 messages not sent yet");
  om::mc::unsentMessageText(msg, sizeof(msg), 0, 120);
  CHECK_STR(msg, "99 DMs not confirmed yet");
  om::mc::unsentMessageText(msg, sizeof(msg), 120, 120);
  CHECK_STR(msg, "99 messages not sent yet, 99 DMs not confirmed yet");
  om::mc::unsentMessageText(msg, sizeof(msg), -5, -5);
  CHECK_STR(msg, "");

  // outboxRemaining counts the parts not yet handed over.
  om::mc::Outbox o;
  CHECK_EQ(om::mc::outboxRemaining(o), 0);
  const char* parts[3] = {"one", "two", "three"};
  CHECK(om::mc::outboxStart(o, false, 0, nullptr, parts, 3, 1000, fakePushAll, nullptr) ==
        om::mc::OutboxStart::Started);
  CHECK_EQ(o.count, 3);
  CHECK_EQ(o.next, 1);
  CHECK_EQ(om::mc::outboxRemaining(o), 2);
  CHECK_EQ(om::mc::unsentMessageCount(0, 0, o), 1);   // the draining channel outbox is ONE message
  CHECK_EQ(om::mc::unsentMessageCount(1, 1, o), 2);   // one single message + the split message
  CHECK_EQ(om::mc::unconfirmedDmCount(0, o), 0);      // a channel outbox is not a DM
  om::mc::outboxCancel(o);
  CHECK_EQ(om::mc::outboxRemaining(o), 0);

  // A DM outbox is counted with the DMs, never as channel messages and never per part.
  uint8_t peer[32] = {0};
  peer[0] = 0x22;
  CHECK(om::mc::outboxStart(o, true, 0, peer, parts, 3, 1000, fakePushAll, nullptr) ==
        om::mc::OutboxStart::Started);
  CHECK(o.dm && om::mc::outboxRemaining(o) == 2);
  CHECK_EQ(om::mc::unsentMessageCount(0, 0, o), 0);
  CHECK_EQ(om::mc::unsentMessageCount(2, 0, o), 2);
  CHECK_EQ(om::mc::unconfirmedDmCount(1, o), 1);   // its pending first part already stands for the DM
  CHECK_EQ(om::mc::unconfirmedDmCount(0, o), 1);   // no pending entry yet: still ONE DM
  om::mc::outboxCancel(o);

  // TxQueue::textCount counts only Text requests, never an advert or a Frame. S556 F7-4: plain vs outbox
  // split parts are reported separately so one split message cannot be counted as several.
  om::mc::TxQueue q;
  CHECK_EQ(q.textCount(), 0);
  CHECK(q.pushText(0, "me", "one"));
  CHECK(q.pushAdvert("me"));
  CHECK(q.pushText(0, "me", "two"));
  CHECK_EQ(q.textCount(), 2);
  CHECK_EQ(q.plainTextCount(), 2);
  CHECK_EQ(q.outboxTextCount(), 0);
  CHECK(q.pushText(0, "me", "[1/3] part", true));
  CHECK_EQ(q.textCount(), 3);
  CHECK_EQ(q.plainTextCount(), 2);
  CHECK_EQ(q.outboxTextCount(), 1);
  CHECK_EQ(q.size(), 4);
  // A separate queue holds two split parts of the same message: both are outbox texts, never plain ones.
  om::mc::TxQueue q2;
  CHECK(q2.pushText(0, "me", "[1/3] part", true));
  CHECK(q2.pushText(0, "me", "[2/3] part", true));
  CHECK_EQ(q2.textCount(), 2);
  CHECK_EQ(q2.plainTextCount(), 0);
  CHECK_EQ(q2.outboxTextCount(), 2);
}

}  // namespace

int main() {
  testFingerprintAndTraceSeenRing();
  testAdvertReplayRule();
  testTraceDeadlineGrows();
  testRouteFloodAndReturnTrigger();
  testDmHashSettingAndDirectPathReturn();
  testAdvertCancel();
  testFailedChannelHelpers();
  testUnsentMessageHelpers();
  printf("test_f1: %d checks, %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
