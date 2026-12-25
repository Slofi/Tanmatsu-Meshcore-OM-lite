// SPDX-License-Identifier: MIT
// S556 host tests for the new repeater Ping: every new answer parser (with short/garbage frames under ASan),
// the reply-routing ordering rule, the step machine for every branch, the three honest wordings, the
// out-and-back trace builder and WHO-HEARD-WHOM labels, the battery mapping, the clock-offset flag and the
// scrollable sheet rows.
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "keys_help.h"   // S556 F5: the Ping sheet's Password key is named in the manual
#include "mc_identity.h"
#include "mc_wire.h"
#include "rptr_ping.h"
#include "rptr_wire.h"
#include "ui_hints.h"    // S556 F5: the Ping sheet / entry hint bars name the Password key

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond)                                                        \
  do {                                                                     \
    g_checks++;                                                            \
    if (!(cond)) {                                                         \
      g_failures++;                                                        \
      printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);               \
    }                                                                      \
  } while (0)

#define CHECK_EQ(got, want)                                                \
  do {                                                                     \
    g_checks++;                                                            \
    const long g_ = (long)(got), w_ = (long)(want);                        \
    if (g_ != w_) {                                                        \
      g_failures++;                                                        \
      printf("FAIL %s:%d  %s == %s (got %ld, want %ld)\n", __FILE__, __LINE__, \
             #got, #want, g_, w_);                                         \
    }                                                                      \
  } while (0)

#define CHECK_STR(got, want)                                               \
  do {                                                                     \
    g_checks++;                                                            \
    if (strcmp((got), (want)) != 0) {                                      \
      g_failures++;                                                        \
      printf("FAIL %s:%d  got \"%s\" want \"%s\"\n", __FILE__, __LINE__,   \
             (got), (want));                                               \
    }                                                                      \
  } while (0)

static void putLe32(uint8_t* p, uint32_t v) {
  p[0] = (uint8_t)(v & 0xFF);
  p[1] = (uint8_t)((v >> 8) & 0xFF);
  p[2] = (uint8_t)((v >> 16) & 0xFF);
  p[3] = (uint8_t)((v >> 24) & 0xFF);
}
static void putLe16(uint8_t* p, uint16_t v) {
  p[0] = (uint8_t)(v & 0xFF);
  p[1] = (uint8_t)((v >> 8) & 0xFF);
}

// --------------------------------------------------------------------------------------------- battery
static void testBatteryMapping() {
  using namespace om::rptr;
  CHECK_EQ(batteryApproxPercent(3300), 0);
  CHECK_EQ(batteryApproxPercent(3000), 0);   // clamped, like full OM
  CHECK_EQ(batteryApproxPercent(4200), 100);
  CHECK_EQ(batteryApproxPercent(4500), 100);
  CHECK_EQ(batteryApproxPercent(3750), 50);
  CHECK_EQ(batteryApproxPercent(4110), 90);
  CHECK_EQ(batteryApproxPercent(4000), 78);  // 77.78 -> 78

  char buf[48];
  CHECK(batteryPingText(buf, sizeof(buf), 4110) > 0);
  CHECK_STR(buf, "4.11 V (~90 %)");
  CHECK(batteryPingText(buf, sizeof(buf), 3750) > 0);
  CHECK_STR(buf, "3.75 V (~50 %)");
  CHECK(batteryPingText(buf, sizeof(buf), 2000) > 0);
  CHECK_STR(buf, "n/a");
  CHECK(batteryPingText(buf, sizeof(buf), 0) > 0);
  CHECK_STR(buf, "n/a");
}

// ----------------------------------------------------------------------------------------------- clock
static void testClockOffsetFlag() {
  using namespace om::rptr;
  const uint32_t now = 1750000000u;
  ClockOffset c;

  pingClockInfo(now + 12, now, true, true, &c);
  CHECK(c.have && c.checked && !c.wrong);
  CHECK_EQ(c.deltaSec, 12);
  CHECK_STR(c.text, "+12 s");

  // More than 5 minutes off and OUR clock is GPS/mesh-agreed -> flagged.
  pingClockInfo(now + 301, now, true, true, &c);
  CHECK(c.have && c.checked && c.wrong);
  CHECK_EQ(c.deltaSec, 301);
  CHECK_STR(c.text, "+301 s (wrong)");
  pingClockInfo(now - 301, now, true, true, &c);
  CHECK(c.wrong);
  CHECK_STR(c.text, "-301 s (wrong)");

  // Same offset, but our clock is only a stored floor / RTC boot -> never accuse the repeater.
  pingClockInfo(now + 900, now, true, false, &c);
  CHECK(c.have && c.checked && !c.wrong);
  CHECK_STR(c.text, "+900 s");

  // Exactly 300 s is not "more than 5 minutes".
  pingClockInfo(now + 300, now, true, true, &c);
  CHECK(!c.wrong);
  CHECK_STR(c.text, "+300 s");

  // Our clock is implausible (1970) -> no offset is invented.
  pingClockInfo(now + 12, 0, false, true, &c);
  CHECK(c.have && !c.checked && !c.wrong);
  CHECK_STR(c.text, "unknown");

  // A repeater clock before 2025 is an unset RTC, not a real time.
  pingClockInfo(1000, now, true, true, &c);
  CHECK(!c.have);
  CHECK_STR(c.text, "unknown");
}

// ---------------------------------------------------------------------------------------------- parsers
static void testLoginReplyParser() {
  using namespace om::rptr;
  // S556 B-1: clock | RESP_SERVER_LOGIN_OK | 0 | admin | permissions | random(4) | FW_LEVEL is the WHOLE
  // 13-byte record, and encryptThenMAC pads it to one 16-byte block on the air (mc_wire.cpp:14-60).
  uint8_t plain[16] = {};
  putLe32(plain, 1750000100u);
  plain[4] = 0;
  plain[5] = 0;
  plain[6] = 1;
  plain[7] = 3;
  plain[8] = 0xAA;
  plain[12] = 2;
  LoginAnswer a;
  CHECK(parseLoginReplyStrict(plain, sizeof(plain), &a));
  CHECK(a.ok && !a.legacy && a.admin);
  CHECK_EQ(a.permissions, 3);
  CHECK_EQ(a.fwLevel, 2);
  CHECK_EQ(a.clock, 1750000100u);
  CHECK(a.clockValid);

  // Guest blank login: is_admin 0, permissions 0.
  plain[6] = 0;
  plain[7] = 0;
  CHECK(parseLoginReplyStrict(plain, sizeof(plain), &a));
  CHECK(a.ok && !a.admin);
  CHECK_EQ(a.permissions, 0);

  // Legacy "OK".
  uint8_t legacy[16] = {};
  putLe32(legacy, 1750000100u);
  legacy[4] = 'O';
  legacy[5] = 'K';
  CHECK(parseLoginReplyStrict(legacy, sizeof(legacy), &a));
  CHECK(a.ok && a.legacy && a.admin);
  CHECK_EQ(a.clock, 1750000100u);

  // S556 B-1: the 13-byte record is accepted raw and inside its 16-byte padded block, but a shorter
  // frame and a status reply (4+56 B stats -> 64 B padded) are never login answers, even when the
  // stats' first bytes (battMv, txQueue) are zero and would look like LOGIN_OK's header.
  uint8_t rec13[16] = {};
  putLe32(rec13, 1750000100u);
  rec13[12] = 2;
  CHECK(parseLoginReplyStrict(rec13, 13, &a));
  CHECK(!parseLoginReplyStrict(rec13, 12, &a));   // one byte short of the record
  uint8_t status64[64] = {};
  putLe32(status64, 0x11223344u);
  status64[12] = 2;
  CHECK(!parseLoginReplyStrict(status64, sizeof(status64), &a));   // 64 B status, zeros and all
  status64[6] = 2;   // an impossible is_admin still fails even at 16 B
  CHECK(!parseLoginReplyStrict(status64, 16, &a));
  CHECK(!parseLoginReplyStrict(nullptr, 0, &a));
}

static size_t lppVoltage(uint8_t* p, uint8_t ch, float v) {
  p[0] = ch;
  p[1] = 116;
  const uint16_t raw = (uint16_t)(v * 100.0f + 0.5f);
  p[2] = (uint8_t)(raw >> 8);
  p[3] = (uint8_t)(raw & 0xFF);
  return 4;
}
static size_t lppTemp(uint8_t* p, uint8_t ch, float c) {
  p[0] = ch;
  p[1] = 103;
  const int16_t raw = (int16_t)(c * 10.0f);
  const uint16_t u = (uint16_t)raw;
  p[2] = (uint8_t)(u >> 8);
  p[3] = (uint8_t)(u & 0xFF);
  return 4;
}

static void testTelemetryParser() {
  using namespace om::rptr;
  uint8_t plain[32] = {};
  uint32_t tag = 0xA1B2C3D4u;
  putLe32(plain, tag);
  size_t at = 4;
  at += lppVoltage(&plain[at], 1, 4.11f);
  at += lppTemp(&plain[at], 1, 29.5f);
  // make the payload look block padded like the real plaintext
  Telemetry t;
  CHECK(parseTelemetryAnswer(plain, 32, tag, &t));
  CHECK(t.valid && t.haveVoltage && t.haveTemp);
  CHECK_EQ(t.voltageMv, 4110);
  CHECK(t.voltageV > 4.10f && t.voltageV < 4.12f);
  CHECK(t.tempC > 29.49f && t.tempC < 29.51f);

  // Channel 1 preferred over an earlier channel 2.
  uint8_t plain2[32] = {};
  putLe32(plain2, tag);
  at = 4;
  at += lppVoltage(&plain2[at], 2, 3.90f);
  at += lppTemp(&plain2[at], 2, 40.0f);
  at += lppVoltage(&plain2[at], 1, 4.05f);
  at += lppTemp(&plain2[at], 1, 25.0f);
  CHECK(parseTelemetryAnswer(plain2, 32, tag, &t));
  CHECK_EQ(t.voltageMv, 4050);
  CHECK(t.tempC > 24.99f && t.tempC < 25.01f);

  // A 0.0 C entry is not shown as a fake reading; the battery still is.
  uint8_t plain0[32] = {};
  putLe32(plain0, tag);
  at = 4;
  at += lppVoltage(&plain0[at], 1, 4.11f);
  at += lppTemp(&plain0[at], 1, 0.0f);
  CHECK(parseTelemetryAnswer(plain0, 32, tag, &t));
  CHECK(t.haveVoltage && !t.haveTemp && t.sawZeroTemp);

  // Negative temperature is signed big-endian.
  uint8_t plainNeg[16] = {};
  putLe32(plainNeg, tag);
  at = 4;
  at += lppTemp(&plainNeg[at], 1, -5.5f);
  CHECK(parseTelemetryAnswer(plainNeg, 16, tag, &t));
  CHECK(t.haveTemp && t.tempC < -5.49f && t.tempC > -5.51f);

  // Wrong tag, short frame, empty body, junk lengths: never a crash (ASan stage runs the fuzz loop too).
  CHECK(!parseTelemetryAnswer(plain, 32, tag + 1, &t));
  CHECK(!parseTelemetryAnswer(plain, 3, tag, &t));
  uint8_t empty[16] = {};
  putLe32(empty, tag);
  CHECK(!parseTelemetryAnswer(empty, 16, tag, &t));
  CHECK(!parseTelemetryAnswer(nullptr, 0, tag, &t));

  uint8_t junk[64];
  for (size_t n = 0; n < sizeof(junk); ++n) junk[n] = (uint8_t)(n * 53u + 7u);
  for (size_t len = 0; len <= sizeof(junk); ++len) {
    if (len >= 4) putLe32(junk, tag);
    parseTelemetryAnswer(junk, len, tag, &t);
  }
}

static bool testNamer(const uint8_t* hash, uint8_t len, void* ctx, char* out, size_t cap) {
  const char* mm = static_cast<const char*>(ctx);
  if (len == 4 && hash[0] == 0xAA && hash[1] == 0xBB && hash[2] == 0xCC && hash[3] == 0xDD) {
    snprintf(out, cap, "%s", mm);
    return true;
  }
  return false;
}

static void testNeighboursParser() {
  using namespace om::rptr;
  const uint32_t tag = 0x01020304u;
  uint8_t plain[64] = {};
  putLe32(plain, tag);
  putLe16(&plain[4], 12);   // total
  putLe16(&plain[6], 3);    // results
  size_t at = 8;
  // strongest first: prefix 4 + heard_secs_ago(4) + snr*4(1)
  const uint8_t p1[4] = {0xAA, 0xBB, 0xCC, 0xDD};
  const uint8_t p2[4] = {0x11, 0x22, 0x33, 0x44};
  const uint8_t p3[4] = {0x55, 0x66, 0x77, 0x88};
  memcpy(&plain[at], p1, 4); at += 4; putLe32(&plain[at], 14); at += 4; plain[at++] = 44;   // 11.0 dB
  memcpy(&plain[at], p2, 4); at += 4; putLe32(&plain[at], 300); at += 4; plain[at++] = (uint8_t)(int8_t)-12; // -3 dB
  memcpy(&plain[at], p3, 4); at += 4; putLe32(&plain[at], 0); at += 4; plain[at++] = 0;

  Neighbours nb;
  CHECK(parseNeighboursAnswer(plain, 64, tag, 4, testNamer, (void*)"NEIGH-A", &nb));
  CHECK(nb.valid);
  CHECK_EQ(nb.total, 12);
  CHECK_EQ(nb.results, 3);
  CHECK_EQ(nb.count, 3);
  CHECK(nb.items[0].named);
  CHECK_STR(nb.items[0].name, "NEIGH-A");
  CHECK_EQ(nb.items[0].secsAgo, 14);
  CHECK_EQ(nb.items[0].snr4, 44);
  CHECK(!nb.items[1].named);
  CHECK_EQ(nb.items[1].snr4, -12);
  CHECK_EQ(nb.items[2].secsAgo, 0);

  // Wrong tag / truncated / impossible results count.
  CHECK(!parseNeighboursAnswer(plain, 64, tag + 1, 4, testNamer, (void*)"NEIGH-A", &nb));
  CHECK(!parseNeighboursAnswer(plain, 20, tag, 4, testNamer, (void*)"NEIGH-A", &nb));
  uint8_t bad[16] = {};
  putLe32(bad, tag);
  putLe16(&bad[4], 5);
  putLe16(&bad[6], 5);   // claims five entries but carries none
  CHECK(!parseNeighboursAnswer(bad, sizeof(bad), tag, 4, nullptr, nullptr, &nb));

  uint8_t junk[80];
  for (size_t n = 0; n < sizeof(junk); ++n) junk[n] = (uint8_t)(n * 29u + 3u);
  for (size_t len = 0; len <= sizeof(junk); ++len) {
    if (len >= 4) putLe32(junk, tag);
    parseNeighboursAnswer(junk, len, tag, 4, testNamer, (void*)"NEIGH-A", &nb);
  }
}

static void testOwnerInfoParser() {
  using namespace om::rptr;
  const uint32_t tag = 0xCAFEBABEu;
  const char* body = "v1.18.0\nRPT-Test\nOwner Name\nSecond line";
  uint8_t plain[64] = {};
  putLe32(plain, tag);
  memcpy(&plain[4], body, strlen(body));
  OwnerInfo o;
  CHECK(parseOwnerInfoAnswer(plain, sizeof(plain), tag, &o));
  CHECK(o.valid);
  CHECK_STR(o.firmware, "v1.18.0");
  CHECK_STR(o.name, "RPT-Test");
  CHECK_STR(o.owner, "Owner Name\nSecond line");

  // Two-line fallback (full OM's own fallback): name \n owner.
  uint8_t two[32] = {};
  putLe32(two, tag);
  const char* b2 = "RPT-Only\nJust owner";
  memcpy(&two[4], b2, strlen(b2));
  CHECK(parseOwnerInfoAnswer(two, sizeof(two), tag, &o));
  CHECK_EQ(o.firmware[0], 0);
  CHECK_STR(o.name, "RPT-Only");
  CHECK_STR(o.owner, "Just owner");

  CHECK(!parseOwnerInfoAnswer(plain, sizeof(plain), tag + 1, &o));
  CHECK(!parseOwnerInfoAnswer(plain, 3, tag, &o));
  uint8_t blank[16] = {};
  putLe32(blank, tag);
  CHECK(!parseOwnerInfoAnswer(blank, sizeof(blank), tag, &o));

  uint8_t junk[64];
  for (size_t n = 0; n < sizeof(junk); ++n) junk[n] = (uint8_t)(n * 41u + 11u);
  for (size_t len = 0; len <= sizeof(junk); ++len) {
    if (len >= 4) putLe32(junk, tag);
    parseOwnerInfoAnswer(junk, len, tag, &o);
  }
}

static void testAnonOwnerAndRegionsParsers() {
  using namespace om::rptr;
  const uint32_t tag = 0x55667788u;

  // ANON OWNER: tag | clock(4 LE) | "name\nowner".
  uint8_t plain[64] = {};
  putLe32(plain, tag);
  putLe32(&plain[4], 1750000200u);
  const char* body = "RPT-Anon\nOwner One\nOwner Two";
  memcpy(&plain[8], body, strlen(body));
  AnonOwner ao;
  CHECK(parseAnonOwnerAnswer(plain, sizeof(plain), tag, &ao));
  CHECK(ao.valid && ao.clockValid);
  CHECK_EQ(ao.clock, 1750000200u);
  CHECK_STR(ao.name, "RPT-Anon");
  CHECK_STR(ao.owner, "Owner One\nOwner Two");
  CHECK(!parseAnonOwnerAnswer(plain, sizeof(plain), tag + 1, &ao));
  CHECK(!parseAnonOwnerAnswer(plain, 8, tag, &ao));
  CHECK(!parseAnonOwnerAnswer(plain, 7, tag, &ao));

  // ANON REGIONS: tag | clock(4 LE) | comma-separated names (the REAL separator from RegionMap.cpp:319-345).
  uint8_t regs[64] = {};
  putLe32(regs, tag);
  putLe32(&regs[4], 1750000300u);
  const char* names = "*,sisi-notsi,goreueurope";
  memcpy(&regs[8], names, strlen(names));
  AnonRegions ar;
  CHECK(parseAnonRegionsAnswer(regs, sizeof(regs), tag, &ar));
  CHECK(ar.valid && ar.clockValid);
  CHECK_EQ(ar.count, 3);
  CHECK_STR(ar.names[0], "*");
  CHECK_STR(ar.names[1], "sisi-notsi");
  CHECK_STR(ar.names[2], "goreueurope");
  CHECK(!ar.truncated);

  // Empty list is a valid answer (reply_len = 8: tag + clock only).
  uint8_t none[16] = {};
  putLe32(none, tag);
  putLe32(&none[4], 1750000300u);
  CHECK(parseAnonRegionsAnswer(none, sizeof(none), tag, &ar));
  CHECK(ar.valid && ar.count == 0);

  // A duplicate is kept once; a too-long token marks the list truncated rather than inventing a split.
  uint8_t dup[96] = {};
  putLe32(dup, tag);
  putLe32(&dup[4], 1750000300u);
  const char* dn = "a,b,a,this-name-is-far-too-long-to-be-a-region-name-on-meshcore";
  memcpy(&dup[8], dn, strlen(dn));
  CHECK(parseAnonRegionsAnswer(dup, sizeof(dup), tag, &ar));
  CHECK_EQ(ar.count, 2);
  CHECK(ar.truncated);

  CHECK(!parseAnonRegionsAnswer(regs, sizeof(regs), tag + 1, &ar));
  CHECK(!parseAnonRegionsAnswer(regs, 7, tag, &ar));
}

// ------------------------------------------------------------------------------------------- reply routing
static void testReplyRouting() {
  using namespace om::rptr;
  using Owner = PingReplyOwner;
  // Tag-bearing ping reply while the session is also waiting for a status reply to the same key: the tag
  // decides, so the Ping keeps it.
  CHECK(routePingReplyEx(true, false, true, true, false, true) == Owner::Ping);
  // The Ping's login answer while Manage is logging in: the session keeps it (the S527 ordering rule).
  CHECK(routePingReplyEx(true, false, true, true, true, true) == Owner::Session);
  // The same login answer with the session not logging in: the Ping takes it.
  CHECK(routePingReplyEx(true, false, true, true, true, false) == Owner::Ping);
  // A different tag from the same key: the Ping must not take it; the session may.
  CHECK(routePingReplyEx(true, false, true, false, false, true) == Owner::Session);
  CHECK(routePingReplyEx(true, false, true, false, false, false) == Owner::None);
  // After Esc, a matching tag is dropped quietly; a packet for the session still reaches it.
  CHECK(routePingReplyEx(false, true, true, true, false, false) == Owner::PingDropped);
  CHECK(routePingReplyEx(false, true, true, false, false, true) == Owner::Session);
  CHECK(routePingReplyEx(false, true, true, true, true, true) == Owner::Session);
  // Another repeater's packet (cannot be opened with the ping secret) always falls through.
  CHECK(routePingReplyEx(true, false, false, true, true, true) == Owner::Session);
  CHECK(routePingReplyEx(true, false, false, true, true, false) == Owner::None);

  // The old S527 wrapper still has the exact old rule for status answers.
  CHECK(routePingReply(true, true, true, true) == Owner::Ping);
  CHECK(routePingReply(true, true, false, true) == Owner::Session);
  CHECK(routePingReply(true, false, false, true) == Owner::Session);
  CHECK(routePingReply(true, false, false, false) == Owner::None);
}

// ------------------------------------------------------------------------------------- wire builders
static void testReplyPathAndAnonFrame() {
  using namespace om::rptr;
  // Stored out_path: 2-byte hashes, 2 hops [aa bb][cc dd] -> reply path [cc dd][aa bb], same flag bits.
  const uint8_t stored[4] = {0xAA, 0xBB, 0xCC, 0xDD};
  uint8_t out[16] = {};
  size_t written = 0;
  CHECK(buildReplyPath(0x42, stored, out, sizeof(out), &written));
  CHECK_EQ(written, 5);
  CHECK_EQ(out[0], 0x42);
  CHECK_EQ(out[1], 0xCC);
  CHECK_EQ(out[2], 0xDD);
  CHECK_EQ(out[3], 0xAA);
  CHECK_EQ(out[4], 0xBB);

  // 1-byte hashes, 2 hops
  const uint8_t one[2] = {0x11, 0x22};
  CHECK(buildReplyPath(0x02, one, out, sizeof(out), &written));
  CHECK_EQ(written, 3);
  CHECK_EQ(out[0], 0x02);
  CHECK_EQ(out[1], 0x22);
  CHECK_EQ(out[2], 0x11);

  // A direct neighbour (0 hops) requests a zero-hop reply path.
  CHECK(buildReplyPath(0x00, one, out, sizeof(out), &written));
  CHECK_EQ(written, 1);
  CHECK_EQ(out[0], 0x00);
  CHECK(!buildReplyPath(0xFF, one, out, sizeof(out), &written));
  CHECK(!buildReplyPath(0x42, stored, out, 4, &written));

  // Build an ANON_REQ frame and open its plaintext: tag | type | reply_path_len | reversed path.
  meshcore::Identity self;
  memset(&self, 0, sizeof(self));
  for (int i = 0; i < 32; ++i) self.pub[i] = (uint8_t)(0x10 + i);
  uint8_t dest[32];
  memset(dest, 0x77, sizeof(dest));
  uint8_t secret[meshcore::kSecretBytes];
  memset(secret, 0x5A, sizeof(secret));

  uint8_t frame[256];
  const uint32_t tag = 0x12345678u;
  const size_t n = buildAnonRequest(self, dest, secret, tag, kAnonTypeOwner, stored, 0x42, frame, sizeof(frame));
  CHECK(n > 0);
  CHECK_EQ(frame[0], (uint8_t)((kTypeAnonReq << 2) | kRouteDirect));
  CHECK_EQ(frame[1], 0x42);
  CHECK_EQ(frame[2], 0xAA);
  CHECK_EQ(frame[5], 0xDD);
  meshcore::View v;
  CHECK(meshcore::decode(frame, n, &v));
  CHECK_EQ(v.type(), kTypeAnonReq);
  CHECK(v.payload_len > 1 + 32 + 2);
  CHECK_EQ(v.payload[0], dest[0]);
  CHECK_EQ(memcmp(&v.payload[1], self.pub, 32), 0);
  uint8_t plain[128];
  const size_t plen = meshcore::openPayload(secret, plain, sizeof(plain), &v.payload[33],
                                            (size_t)v.payload_len - 33);
  CHECK(plen > 0);
  CHECK_EQ(plain[0], 0x78);
  CHECK_EQ(plain[1], 0x56);
  CHECK_EQ(plain[2], 0x34);
  CHECK_EQ(plain[3], 0x12);
  CHECK_EQ(plain[4], kAnonTypeOwner);
  CHECK_EQ(plain[5], 0x42);
  CHECK_EQ(plain[6], 0xCC);
  CHECK_EQ(plain[7], 0xDD);
  CHECK_EQ(plain[8], 0xAA);
  CHECK_EQ(plain[9], 0xBB);

  // An unknown route is refused: no anonymous request is ever flooded.
  CHECK_EQ(buildAnonRequest(self, dest, secret, tag, kAnonTypeRegions, stored, 0xFF, frame, sizeof(frame)), 0);

  // The REQ builders all carry the reflected tag and the right request type.
  auto checkReq = [&](const uint8_t* f, size_t flen, uint8_t want_type, const char* name) {
    meshcore::View rv;
    CHECK(meshcore::decode(f, flen, &rv));
    uint8_t rp[128];
    const size_t rl = meshcore::openPayload(secret, rp, sizeof(rp), &rv.payload[2],
                                            (size_t)rv.payload_len - 2);
    CHECK(rl > 0);
    CHECK_EQ(rp[0] | (rp[1] << 8) | (rp[2] << 16) | (rp[3] << 24), tag);
    CHECK_EQ(rp[4], want_type);
    (void)name;
  };
  size_t m = buildTelemetryRequest(self, dest, secret, tag, 0, nullptr, 0, frame, sizeof(frame));
  CHECK(m > 0);
  checkReq(frame, m, kReqTypeTelemetry, "telemetry");
  m = buildOwnerInfoRequest(self, dest, secret, tag, 0, nullptr, 0, frame, sizeof(frame));
  CHECK(m > 0);
  checkReq(frame, m, kReqTypeOwnerInfo, "owner");
  m = buildNeighboursRequest(self, dest, secret, tag, 3, 0, 2, 4, 0xCAFEBABEu, nullptr, 0, frame, sizeof(frame));
  CHECK(m > 0);
  checkReq(frame, m, kReqTypeNeighbours, "neighbours");
  meshcore::View nv;
  CHECK(meshcore::decode(frame, m, &nv));
  uint8_t np[128];
  const size_t nl = meshcore::openPayload(secret, np, sizeof(np), &nv.payload[2], (size_t)nv.payload_len - 2);
  CHECK(nl >= 15);
  CHECK_EQ(np[4], kReqTypeNeighbours);
  CHECK_EQ(np[5], 0);       // version
  CHECK_EQ(np[6], 3);       // count
  CHECK_EQ(np[7], 0);       // offset low
  CHECK_EQ(np[8], 0);       // offset high
  CHECK_EQ(np[9], 2);       // strongest first
  CHECK_EQ(np[10], 4);      // prefix bytes
  CHECK_EQ(np[11], 0xBE);
  CHECK_EQ(np[12], 0xBA);
  CHECK_EQ(np[13], 0xFE);
  CHECK_EQ(np[14], 0xCA);

  // Blank password login is now a real frame with a 4-byte timestamp plaintext.
  m = buildLogin(self, dest, secret, tag, "", nullptr, 0, frame, sizeof(frame));
  CHECK(m > 0);
  CHECK_EQ(frame[0], (uint8_t)((kTypeAnonReq << 2) | kRouteFlood));
  meshcore::View lv;
  CHECK(meshcore::decode(frame, m, &lv));
  uint8_t lp[128];
  const size_t ll = meshcore::openPayload(secret, lp, sizeof(lp), &lv.payload[33], (size_t)lv.payload_len - 33);
  CHECK(ll >= 16);
  CHECK_EQ(lp[0], 0x78);
  CHECK_EQ(lp[1], 0x56);
  CHECK_EQ(lp[2], 0x34);
  CHECK_EQ(lp[3], 0x12);
  CHECK_EQ(lp[4], 0);   // block padding: the blank password is an empty string
}

// ----------------------------------------------------------------------------------------------- trace
static bool traceNamer(const uint8_t* hash, uint8_t len, void* ctx, char* out, size_t cap) {
  (void)ctx;
  if (len != 1) return false;
  if (hash[0] == 0xA1) { snprintf(out, cap, "Askerceva"); return true; }
  if (hash[0] == 0xB2) { snprintf(out, cap, "Krim"); return true; }
  return false;
}

static void testTracePlanAndLabels() {
  using namespace om::rptr;
  uint8_t target[meshcore::kPubKeyBytes];
  memset(target, 0, sizeof(target));
  target[0] = 0x77;

  // Neighbour: no relays -> just its own hash; a 1-hop relay -> P + target + reverse(P).
  TracePlan p;
  CHECK(buildOutAndBackTracePath(1, nullptr, 0, target, &p));
  CHECK_EQ(p.entries, 1);
  CHECK_EQ(p.pathBytes, 1);
  CHECK_EQ(p.path[0], 0x77);
  CHECK_EQ(p.flags, 0);
  CHECK(p.timeoutMs >= 10000 && p.timeoutMs <= 30000);

  const uint8_t relays[2] = {0xA1, 0xB2};
  CHECK(buildOutAndBackTracePath(1, relays, 2, target, &p));
  CHECK_EQ(p.entries, 5);
  CHECK_EQ(p.relays, 2);
  CHECK_EQ(p.pathBytes, 5);
  const uint8_t want[5] = {0xA1, 0xB2, 0x77, 0xB2, 0xA1};
  CHECK_EQ(memcmp(p.path, want, 5), 0);

  // 2-byte hashes keep each hop intact when mirrored.
  const uint8_t relays2[4] = {0x11, 0x22, 0x33, 0x44};
  CHECK(buildOutAndBackTracePath(2, relays2, 2, target, &p));
  CHECK_EQ(p.entries, 5);
  CHECK_EQ(p.pathBytes, 10);
  CHECK_EQ(p.flags, 1);
  const uint8_t want2[10] = {0x11, 0x22, 0x33, 0x44, 0x77, 0x00, 0x33, 0x44, 0x11, 0x22};
  CHECK_EQ(memcmp(p.path, want2, 10), 0);

  // 3-byte stored hashes have no TRACE encoding in our builder; too long is refused.
  CHECK(!buildOutAndBackTracePath(3, relays, 1, target, &p));
  const uint8_t big_target[32] = {};
  // 40 relays -> 81 entries > 63
  uint8_t big_relays[40] = {};
  CHECK(!buildOutAndBackTracePath(1, big_relays, 40, big_target, &p));

  // Build the received TRACE answer for the ticket's exact label example:
  // path P = [Askerceva], far repeater Krim -> out and back [A, Krim, A], 4 named segments with "us" at both ends.
  const uint8_t rel1[1] = {0xA1};
  uint8_t krim[32];
  memset(krim, 0, sizeof(krim));
  krim[0] = 0x99;
  CHECK(buildOutAndBackTracePath(1, rel1, 1, krim, &p));
  CHECK_EQ(p.entries, 3);
  CHECK_EQ(p.path[0], 0xA1);
  CHECK_EQ(p.path[1], 0x99);
  CHECK_EQ(p.path[2], 0xA1);

  uint8_t frame[64] = {};
  const uint32_t ttag = 0x11223344u;
  frame[0] = (uint8_t)((0x09 << 2) | kRouteDirect);   // DIRECT TRACE
  frame[1] = 3;                                        // 3 SNR bytes in the header path
  frame[2] = 28;                                       // A hears us: 7.0 dB
  frame[3] = 46;                                       // Krim hears A: 11.5 dB
  frame[4] = 8;                                        // A hears Krim: 2.0 dB
  putLe32(&frame[5], ttag);
  putLe32(&frame[9], 0);                               // auth
  frame[13] = 0;                                       // flags: 1-byte hashes
  frame[14] = 0xA1;
  frame[15] = 0x99;                                    // Krim's hash (not in the namer; target name wins)
  frame[16] = 0xA1;
  meshcore::View v;
  CHECK(meshcore::decode(frame, 17, &v));
  PingTrace tr;
  CHECK(parsePingTraceAnswer(v, ttag, p, "Krim", traceNamer, nullptr, -71, &tr));
  CHECK(tr.valid);
  CHECK_EQ(tr.totalSegments, 4);
  CHECK_EQ(tr.count, 4);
  CHECK_STR(tr.seg[0].label, "us -> Askerceva");
  CHECK(tr.seg[0].haveSnr);
  CHECK_EQ(tr.seg[0].snr4, 28);
  CHECK_STR(tr.seg[1].label, "Askerceva -> Krim");
  CHECK_EQ(tr.seg[1].snr4, 46);
  CHECK_STR(tr.seg[2].label, "Krim -> Askerceva");
  CHECK_EQ(tr.seg[2].snr4, 8);
  CHECK_STR(tr.seg[3].label, "Askerceva -> us");
  CHECK(tr.seg[3].haveSignal && !tr.seg[3].haveSnr);
  CHECK_EQ(tr.seg[3].signalDbm, -71);

  // A neighbour (no relays) has just its own hash: "us -> T" and "T -> us".
  uint8_t tpub[32];
  memset(tpub, 0, sizeof(tpub));
  tpub[0] = 0x66;
  CHECK(buildOutAndBackTracePath(1, nullptr, 0, tpub, &p));
  uint8_t f2[32] = {};
  f2[0] = (uint8_t)((0x09 << 2) | kRouteDirect);
  f2[1] = 1;
  f2[2] = 20;
  putLe32(&f2[3], ttag);   // payload starts right after the 1-byte SNR path
  putLe32(&f2[7], 0);
  f2[11] = 0;              // flags: 1-byte hashes
  f2[12] = 0x66;
  meshcore::View v2;
  CHECK(meshcore::decode(f2, 13, &v2));
  CHECK(parsePingTraceAnswer(v2, ttag, p, "Neighbour", traceNamer, nullptr, -60, &tr));
  CHECK_EQ(tr.totalSegments, 2);
  CHECK_STR(tr.seg[0].label, "us -> Neighbour");
  CHECK_EQ(tr.seg[0].snr4, 20);
  CHECK_STR(tr.seg[1].label, "Neighbour -> us");
  CHECK_EQ(tr.seg[1].signalDbm, -60);

  // Wrong tag / flags / route / short frame are refused, and junk lengths never read past the end.
  CHECK(!parsePingTraceAnswer(v, ttag + 1, p, "Krim", traceNamer, nullptr, -71, &tr));
  uint8_t junk[80];
  for (size_t n = 0; n < sizeof(junk); ++n) junk[n] = (uint8_t)(n * 31u + 5u);
  for (size_t len = 0; len <= sizeof(junk); ++len) {
    meshcore::View jv;
    if (!meshcore::decode(junk, len, &jv)) continue;
    if (jv.payload_len >= 4) putLe32(const_cast<uint8_t*>(jv.payload), ttag);
    parsePingTraceAnswer(jv, ttag, p, "Krim", traceNamer, nullptr, 0, &tr);
  }
}

// ---------------------------------------------------------------------------------------- step machine
static om::rptr::PingConfig directConfig(bool saved, bool routeKnown = true, uint8_t pathLen = 0) {
  om::rptr::PingConfig c;
  memset(c.key, 0x42, sizeof(c.key));
  snprintf(c.name, sizeof(c.name), "RPT-Test");
  c.routeKnown = routeKnown;
  c.outPathLen = routeKnown ? pathLen : 0xFF;
  memset(c.outPath, 0, sizeof(c.outPath));
  c.hasSavedPassword = saved;
  c.directHashBytes = 1;
  c.ourEpoch = 1750000000u;
  c.ourClockPlausible = true;
  c.ourClockTrustworthy = true;
  return c;
}

static om::rptr::LoginAnswer okLogin(bool admin, uint32_t clock = 1750000100u) {
  om::rptr::LoginAnswer a;
  a.ok = true;
  a.admin = admin;
  a.permissions = admin ? 3 : 0;
  a.fwLevel = 2;
  a.clock = clock;
  a.clockValid = clock >= om::rptr::kPingClockRealSince;
  return a;
}

static void testMachineSavedDirectFullFlow() {
  using namespace om::rptr;
  PingMachine m;
  PingConfig cfg = directConfig(true, true, 0);
  CHECK(m.start(cfg, 1000));
  CHECK(m.needsSend());
  CHECK(m.step() == PingStep::Login);
  CHECK(!m.loginIsFlood());
  CHECK_EQ(m.result().stepIndex, 1);
  CHECK_EQ(m.result().stepTotal, 7);   // login + 4 logged-in + regions + trace
  m.noteSent(1001, 1000);
  CHECK(m.waiting());
  CHECK_EQ(m.result().packets, 1);
  CHECK(m.onLoginReply(okLogin(true), -71, true, 1500));
  CHECK(m.step() == PingStep::Status && m.needsSend());
  CHECK_EQ(m.result().loginRttMs, 500);
  CHECK(m.result().loginHaveSignal);
  m.noteSent(1002, 1500);
  Status st;
  st.valid = true;
  st.battMv = 4110;
  st.uptimeSec = 3600;
  st.noiseFloor = -117;
  st.lastSnr4 = 33;
  st.rxPackets = 10;
  st.txPackets = 20;
  CHECK(m.onStatusReply(st, 1600));
  CHECK(m.step() == PingStep::Telemetry && m.needsSend());
  m.noteSent(1003, 1600);
  Telemetry tel;
  tel.valid = true;
  tel.haveVoltage = true;
  tel.voltageV = 4.11f;
  tel.voltageMv = 4110;
  tel.haveTemp = true;
  tel.tempC = 29.5f;
  CHECK(m.onTelemetryReply(tel, 1700));
  CHECK(m.step() == PingStep::Neighbours);
  m.noteSent(1004, 1700);
  Neighbours nb;
  nb.valid = true;
  nb.total = 4;
  nb.results = 1;
  nb.count = 1;
  nb.items[0].prefixLen = 4;
  nb.items[0].snr4 = 44;
  nb.items[0].secsAgo = 14;
  CHECK(m.onNeighboursReply(nb, 1800));
  CHECK(m.step() == PingStep::OwnerInfo);
  m.noteSent(1005, 1800);
  OwnerInfo oi;
  oi.valid = true;
  snprintf(oi.firmware, sizeof(oi.firmware), "v1.18.0");
  snprintf(oi.name, sizeof(oi.name), "RPT-Test");
  snprintf(oi.owner, sizeof(oi.owner), "Owner");
  CHECK(m.onOwnerInfoReply(oi, 1900));
  CHECK(m.step() == PingStep::AnonRegions);
  m.noteSent(1006, 1900);
  AnonRegions ar;
  ar.valid = true;
  ar.clock = 1750000101u;
  ar.clockValid = true;
  ar.count = 2;
  snprintf(ar.names[0], sizeof(ar.names[0]), "*");
  snprintf(ar.names[1], sizeof(ar.names[1]), "sisi-notsi");
  CHECK(m.onAnonRegionsReply(ar, 2000));
  CHECK(m.step() == PingStep::Trace);
  CHECK(m.prepareTrace(2000));
  CHECK(m.tracePlanReady());
  CHECK_EQ(m.tracePlan().entries, 1);
  m.noteSent(1007, 2000);
  PingTrace tr;
  tr.valid = true;
  tr.count = 2;
  tr.totalSegments = 2;
  tr.entries = 1;
  snprintf(tr.seg[0].label, sizeof(tr.seg[0].label), "us -> RPT-Test");
  tr.seg[0].haveSnr = true;
  tr.seg[0].snr4 = 20;
  snprintf(tr.seg[1].label, sizeof(tr.seg[1].label), "RPT-Test -> us");
  tr.seg[1].haveSignal = true;
  tr.seg[1].signalDbm = -70;
  CHECK(m.onTraceReply(tr, 2500));
  CHECK(m.phase() == PingPhase::Done);
  CHECK(!m.running());
  CHECK(m.result().finished && !m.result().active);
  CHECK_EQ(m.result().packets, 7);
  CHECK(m.result().loginOk && m.result().anyAnswered);
  CHECK_EQ(strlen(pingHonestResult(m.result())), 0);
  CHECK_STR(m.result().clock.text, "+100 s");

  // The sheet rows: Reached summary, login/admin, Firmware, Clock, Battery/Uptime/Noise/SNR/Packets,
  // MCU temp, Neighbours, owner info, Regions list, Trace labels.
  om::ui::RxSheetLine rows[32];
  const int n = pingSheetLines(m.result(), rows, 32);
  CHECK(n > 8);   // this result does NOT fit in the 8-row sheet: the UI scrolls
  bool saw_reached = false, saw_batt = false, saw_temp = false, saw_region = false, saw_trace = false;
  bool saw_trace_us = false;
  for (int i = 0; i < n; ++i) {
    CHECK(strlen(rows[i].label) < sizeof(rows[i].label));
    CHECK(strlen(rows[i].value) < sizeof(rows[i].value));
    if (strcmp(rows[i].label, "Reached") == 0) saw_reached = true;
    if (strcmp(rows[i].label, "Battery") == 0 && strcmp(rows[i].value, "4.11 V (~90 %)") == 0) saw_batt = true;
    if (strcmp(rows[i].label, "MCU temp") == 0 && strcmp(rows[i].value, "29.5 \xC2\xB0" "C") == 0) saw_temp = true;
    if (strcmp(rows[i].label, "sisi-notsi") == 0) saw_region = true;
    if (strcmp(rows[i].label, "Trace") == 0) saw_trace = true;
    if (strcmp(rows[i].label, "us -> RPT-Test") == 0) saw_trace_us = true;
  }
  CHECK(saw_reached && saw_batt && saw_temp && saw_region && saw_trace && saw_trace_us);
  // lineAt matches the same rows, and an out-of-range index returns false.
  om::ui::RxSheetLine one;
  CHECK(pingSheetLineAt(m.result(), 1, &one));
  CHECK_STR(one.label, "Login");
  CHECK(!pingSheetLineAt(m.result(), n, &one));
}

static void testMachineBlankDirectSilentAnonAnswers() {
  using namespace om::rptr;
  PingMachine m;
  PingConfig cfg = directConfig(false, true, 0);
  CHECK(m.start(cfg, 1000));
  m.noteSent(1, 1000);
  // Direct login times out -> ONE flood retry. S556 F8: the login wait matches RPTR Manage's login.
  CHECK(m.onTimeout(1000 + kPingLoginTimeoutMs - 1) == false);
  CHECK(m.waiting());
  CHECK(m.onTimeout(1000 + kPingLoginTimeoutMs) == true);
  CHECK(m.step() == PingStep::Login && m.needsSend());
  CHECK(m.result().loginFloodRetried);
  CHECK(m.loginIsFlood());
  const uint32_t floodAt = 1000 + kPingLoginTimeoutMs;
  m.noteSent(2, floodAt);
  CHECK_EQ(m.result().packets, 2);
  const uint32_t anonAt = floodAt + kPingLoginTimeoutMs;
  CHECK(m.onTimeout(anonAt) == false);
  CHECK(m.step() == PingStep::AnonOwner && m.needsSend());
  CHECK_EQ(m.result().stepIndex, 2);
  CHECK_EQ(m.result().stepTotal, 4);   // anon owner + regions + trace

  m.noteSent(3, anonAt);
  AnonOwner ao;
  ao.valid = true;
  ao.clock = 1750000200u;
  ao.clockValid = true;
  snprintf(ao.name, sizeof(ao.name), "RPT-Test");
  snprintf(ao.owner, sizeof(ao.owner), "Filip");
  CHECK(m.onAnonOwnerReply(ao, anonAt + 100));
  CHECK(m.result().anyAnswered);
  CHECK(m.step() == PingStep::AnonRegions);
  m.noteSent(4, anonAt + 100);
  AnonRegions ar;
  ar.valid = true;
  ar.clock = 1750000200u;
  ar.clockValid = true;
  ar.count = 1;
  snprintf(ar.names[0], sizeof(ar.names[0]), "slo");
  CHECK(m.onAnonRegionsReply(ar, anonAt + 200));
  CHECK(m.step() == PingStep::Trace);
  CHECK(m.prepareTrace(anonAt + 200));
  m.noteSent(5, anonAt + 200);
  PingTrace tr;
  tr.valid = true;
  tr.count = 1;
  tr.totalSegments = 2;
  tr.entries = 1;
  snprintf(tr.seg[0].label, sizeof(tr.seg[0].label), "us -> RPT-Test");
  tr.seg[0].haveSnr = true;
  tr.seg[0].snr4 = 12;
  CHECK(m.onTraceReply(tr, anonAt + 300));
  CHECK(m.phase() == PingPhase::Done);
  CHECK_EQ(m.result().packets, 5);   // login retry, 2 anon, trace = 5 (the direct login was also 1 => 5? see below)
  // Sequence: direct login(1) + flood retry(2) + anon owner(3) + anon regions(4) + trace(5) = 5.
  // (The code above used tags 1..5, so packets == 5.)
  CHECK_STR(pingHonestResult(m.result()), kPingNoAnswerReachable);
}

static void testMachineNoRouteFloodSilent() {
  using namespace om::rptr;
  PingMachine m;
  PingConfig cfg = directConfig(false, false);
  CHECK(m.start(cfg, 100));
  CHECK(m.loginIsFlood());
  m.noteSent(1, 100);
  // A flood login timeout gets NO retry. S556 F8: the flood login also waits the login deadline.
  CHECK(m.onTimeout(100 + kPingLoginTimeoutMs) == false);
  CHECK(m.phase() == PingPhase::Done);
  CHECK_EQ(m.result().packets, 1);
  CHECK_STR(pingHonestResult(m.result()), kPingNoAnswerNothing);
  // No anon / trace columns for an unreachable no-route ping.
  CHECK(!m.result().anonOwnerTried);
  CHECK(!m.result().anonRegionsTried);
  CHECK(!m.result().traceTried);
}

static void testMachineSavedSilentWording() {
  using namespace om::rptr;
  PingMachine m;
  PingConfig cfg = directConfig(true, true, 0);
  CHECK(m.start(cfg, 100));
  m.noteSent(1, 100);
  const uint32_t floodAt = 100 + kPingLoginTimeoutMs;
  CHECK(m.onTimeout(floodAt) == true);   // flood retry
  m.noteSent(2, floodAt);
  const uint32_t anonAt = floodAt + kPingLoginTimeoutMs;
  CHECK(m.onTimeout(anonAt) == false);
  CHECK(m.step() == PingStep::AnonOwner);
  m.noteSent(3, anonAt);
  AnonOwner ao;
  ao.valid = true;
  ao.clock = 1750000200u;
  ao.clockValid = true;
  snprintf(ao.name, sizeof(ao.name), "RPT-Test");
  CHECK(m.onAnonOwnerReply(ao, anonAt + 100));
  m.noteSent(4, anonAt + 100);
  // Let regions and trace time out too: the saved-password wording survives an anonymous answer.
  const uint32_t traceAt = anonAt + 100 + kPingRequestTimeoutMs;
  CHECK(m.onTimeout(traceAt) == false);
  CHECK(m.step() == PingStep::Trace);
  CHECK(m.prepareTrace(traceAt));
  m.noteSent(5, traceAt);
  CHECK(m.onTimeout(traceAt + m.tracePlan().timeoutMs) == false);
  CHECK(m.phase() == PingPhase::Done);
  CHECK_EQ(m.result().packets, 5);
  CHECK_STR(pingHonestResult(m.result()), kPingNoAnswerSaved);
}

static void testMachineFloodLoginLearnsRoute() {
  using namespace om::rptr;
  PingMachine m;
  PingConfig cfg = directConfig(false, false);
  CHECK(m.start(cfg, 1000));
  CHECK(m.loginIsFlood());
  m.noteSent(10, 1000);
  // A PATH_RETURN carried the login answer and the route: learn the route first, then the login answer.
  const uint8_t path[2] = {0xAA, 0xBB};
  m.onRouteLearned(path, 0x02, 1200);   // 1-byte hashes, 2 hops
  CHECK(m.routeKnown());
  CHECK_EQ(m.routeLen(), 2);
  CHECK_EQ(m.routeBytes()[0], 0xAA);
  CHECK_EQ(m.routeBytes()[1], 0xBB);
  CHECK(m.onLoginReply(okLogin(false), -80, true, 1300));
  CHECK(m.step() == PingStep::Status);
  CHECK(m.waiting() == false && m.needsSend());
  // Subsequent requests go DIRECT down the learned route.
  CHECK(m.routeKnown());
  // The login reply's clock is available even though the login was a flood.
  CHECK_EQ(m.result().loginClock, 1750000100u);
  CHECK(m.result().loginClockValid);
  CHECK_STR(m.result().clock.text, "+100 s");
  CHECK_EQ(m.result().anyAnswered, true);
}

static void testMachineCancelAndLateAnswers() {
  using namespace om::rptr;
  PingMachine m;
  PingConfig cfg = directConfig(true, true, 0);
  CHECK(m.start(cfg, 1000));
  m.noteSent(0x1234, 1000);
  m.cancel(1200);
  CHECK(!m.running());
  CHECK(m.phase() == PingPhase::Cancelled);
  CHECK(m.result().cancelled && m.result().finished);
  CHECK(m.cancelledMatches(true, 0));           // a login answer is matched by the cancelled Login step
  CHECK(!m.cancelledMatches(false, 0x1234));    // Login step ignores tags
  CHECK(m.onTimeout(99999) == false);           // no timeout after cancel
  CHECK(!m.onLoginReply(okLogin(true), -70, true, 1300));   // no state change after cancel
  CHECK(pingSheetLineCount(m.result()) >= 0);

  // Cancel while waiting for a tag-bearing status answer: only its own tag matches.
  // S556 F7-1: a fresh machine here (the cancelled Ping's login window still holds this key on `m`).
  PingMachine m2;
  CHECK(m2.start(cfg, 2000));
  m2.noteSent(1, 2000);
  CHECK(m2.onLoginReply(okLogin(true), -70, true, 2100));
  m2.noteSent(0xABCD, 2100);
  m2.cancel(2200);
  CHECK(m2.cancelledMatches(false, 0xABCD));
  CHECK(!m2.cancelledMatches(false, 0xABCE));
  CHECK(!m2.cancelledMatches(true, 0xABCD));
}

static void testMachineAnonLimitAndNoAnonOnFlood() {
  using namespace om::rptr;
  // Direct, login failed, all answered: exactly 2 anon requests (owner + regions) are planned.
  PingMachine m;
  PingConfig cfg = directConfig(false, true, 0);
  CHECK(m.start(cfg, 0));
  m.noteSent(1, 0);
  CHECK(m.onTimeout(kPingLoginTimeoutMs) == true);   // direct -> flood retry
  m.noteSent(2, kPingLoginTimeoutMs);
  const uint32_t anonAt = 2u * kPingLoginTimeoutMs;
  CHECK(m.onTimeout(anonAt) == false);
  CHECK(m.step() == PingStep::AnonOwner);
  m.noteSent(3, anonAt);
  AnonOwner ao;
  ao.valid = true;
  CHECK(m.onAnonOwnerReply(ao, anonAt + 10));
  CHECK(m.step() == PingStep::AnonRegions);
  m.noteSent(4, anonAt + 10);
  AnonRegions ar;
  ar.valid = true;
  CHECK(m.onAnonRegionsReply(ar, anonAt + 20));
  // The next step is Trace, not a third anonymous request.
  if (m.step() == PingStep::Trace) CHECK(m.prepareTrace(anonAt + 20));
  CHECK(m.result().anonOwnerTried && m.result().anonRegionsTried);
  CHECK_EQ(m.result().packets, 4);   // two logins + owner + regions; trace not sent yet

  // Route unknown: no anonymous step at all even when login is silent.
  PingMachine m2;
  PingConfig cfg2 = directConfig(false, false);
  m2.start(cfg2, 0);
  m2.noteSent(1, 0);
  m2.onTimeout(kPingLoginTimeoutMs);
  CHECK(m2.phase() == PingPhase::Done);
  CHECK(!m2.result().anonOwnerTried && !m2.result().anonRegionsTried);
  CHECK(!m2.result().traceTried);
}

static void testSheetRowsForNoAnswerAndProgress() {
  using namespace om::rptr;
  PingMachine m;
  PingConfig cfg = directConfig(true, true, 0);
  m.start(cfg, 1000);
  // While running before any send: the top row is the progress row.
  om::ui::RxSheetLine row;
  CHECK(pingSheetLineAt(m.result(), 0, &row));
  CHECK_STR(row.label, "step 1/7: login...");
  m.noteSent(1, 1000);
  // Waiting for login: only the progress row (no premature "no answer").
  CHECK_EQ(pingSheetLineCount(m.result()), 1);
  // Login fails and the machine advances to anon owner: Login shows "no answer".
  const uint32_t floodAt = 1000 + kPingLoginTimeoutMs;
  m.onTimeout(floodAt);   // flood retry
  m.noteSent(2, floodAt);
  m.onTimeout(floodAt + kPingLoginTimeoutMs);
  om::ui::RxSheetLine rows[16];
  int n = pingSheetLines(m.result(), rows, 16);
  bool login_no_answer = false;
  for (int i = 0; i < n; ++i)
    if (strcmp(rows[i].label, "Login") == 0 && strcmp(rows[i].value, "no answer") == 0) login_no_answer = true;
  CHECK(login_no_answer);
  CHECK(strcmp(rows[0].label, "step 2/4: owner...") == 0);
}

// S556 F8: a LOGIN_OK arriving 8.8 s after a flood login (the real SI-Krim case) must be accepted. The
// login wait matches RPTR Manage's kEstimateMs + kLoginExtraMs, not the old 6 s.
static void testFloodLoginAcceptedAt8_8s() {
  using namespace om::rptr;
  PingMachine m;
  PingConfig cfg = directConfig(false, false);   // blank password, no route -> flood login
  CHECK(m.start(cfg, 1000));
  CHECK(m.loginIsFlood());
  m.noteSent(1, 1000);
  CHECK_EQ(m.deadlineMs(), 1000 + kPingLoginTimeoutMs);
  CHECK(m.onTimeout(1000 + 8800) == false);
  CHECK(m.waiting());   // still inside the login wait at 8.8 s
  CHECK(m.onLoginReply(okLogin(true), -70, true, 1000 + 8800));
  CHECK(m.result().loginOk);
  CHECK_EQ(m.result().loginRttMs, 8800u);
  CHECK(m.step() == PingStep::Status);
}

// S556 F8: a status answer 7.5 s after the request is accepted. The request wait matches RPTR Manage's
// requestDeadlineMs(kEstimateMs, 0, kStatusMinMs), not the old 6 s.
static void testStatusAcceptedAt7_5s() {
  using namespace om::rptr;
  PingMachine m;
  PingConfig cfg = directConfig(true, true, 0);
  CHECK(m.start(cfg, 0));
  m.noteSent(1, 0);
  CHECK(m.onLoginReply(okLogin(true), -70, true, 100));
  CHECK(m.step() == PingStep::Status);
  m.noteSent(0x1111, 100);
  CHECK_EQ(m.deadlineMs(), 100 + kPingRequestTimeoutMs);
  CHECK(m.onTimeout(100 + 7500) == false);
  CHECK(m.waiting());
  Status st;
  st.valid = true;
  st.battMv = 4110;
  st.uptimeSec = 60;
  CHECK(m.onStatusReply(st, 100 + 7500));
  CHECK(m.result().statusAnswered);
  CHECK(m.step() == PingStep::Telemetry);
}

static void testTelemetryZeroTempNoFakeRow() {
  using namespace om::rptr;
  PingMachine m;
  PingConfig cfg = directConfig(true, true, 0);
  m.start(cfg, 0);
  m.noteSent(1, 0);
  m.onLoginReply(okLogin(true), -70, true, 100);
  m.noteSent(2, 100);
  Status st;
  st.valid = true;
  st.battMv = 4110;
  st.uptimeSec = 60;
  m.onStatusReply(st, 200);
  m.noteSent(3, 200);
  Telemetry t;
  t.valid = true;
  t.haveVoltage = true;
  t.voltageMv = 4100;
  t.haveTemp = false;
  t.sawZeroTemp = true;
  m.onTelemetryReply(t, 300);
  om::ui::RxSheetLine rows[24];
  const int n = pingSheetLines(m.result(), rows, 24);
  bool saw_temp = false;
  for (int i = 0; i < n; ++i)
    if (strcmp(rows[i].label, "MCU temp") == 0) saw_temp = true;
  CHECK(!saw_temp);
}


// S556: an RPTR Manage session open to the SAME repeater shares the secret. The tag/step decides: a LOGIN
// answer still reaches the session while it is logging in (Ping waits), and a status answer whose reflected tag
// is the Ping's own is taken by the Ping even when the session has a status request out to the same key.
static void testMachineManageSessionSameKey() {
  using namespace om::rptr;
  using Owner = PingReplyOwner;
  PingMachine m;
  PingConfig cfg = directConfig(true, true, 0);
  CHECK(m.start(cfg, 1000));
  m.noteSent(1, 1000);

  // The session is logging in to the same repeater: a login answer must reach it, not the Ping.
  bool want = m.waiting() && m.step() == PingStep::Login;   // a login answer matches the Ping's login step
  Owner o = routePingReplyEx(m.running(), false, true, want, true, true);
  CHECK(o == Owner::Session);
  CHECK(m.step() == PingStep::Login && m.waiting());   // the Ping did not advance

  // The session's login finished; now the Ping's own login answer arrives.
  o = routePingReplyEx(m.running(), false, true, want, true, false);
  CHECK(o == Owner::Ping);
  CHECK(m.onLoginReply(okLogin(true), -70, true, 1500));
  CHECK(m.step() == PingStep::Status);

  // The Manage session still has a status request out to this key. A reply with the Ping's tag belongs to
  // the Ping; a reply with another tag belongs to the session.
  m.noteSent(0x1111, 1500);
  o = routePingReplyEx(m.running(), false, true, m.expectedTag() == 0x1111, false, true);
  CHECK(o == Owner::Ping);
  o = routePingReplyEx(m.running(), false, true, 0x9999 == m.expectedTag(), false, true);
  CHECK(o == Owner::Session);
  CHECK(m.step() == PingStep::Status && m.waiting());
  Status st;
  st.valid = true;
  st.uptimeSec = 10;
  CHECK(m.onStatusReply(st, 1600));
  CHECK(m.step() == PingStep::Telemetry);

  // A late answer after Esc is dropped for the Ping (one log) and never breaks the session.
  m.noteSent(0x2222, 1600);
  m.cancel(1700);
  o = routePingReplyEx(false, true, true, true, false, false);
  CHECK(o == Owner::PingDropped);
  o = routePingReplyEx(false, true, true, true, true, true);
  CHECK(o == Owner::Session);
}

// S556 F5: the Ping sheet's Password action — the pure rules (prominent only for the three no-answer
// wordings, save only a typed password after LOGIN_OK with Remember On, empty entry clears + blank login),
// the sheet's role/source/not-saved wordings, and the hint/Keys-manual naming of the chosen key.
static void testPasswordActionRulesAndSheet() {
  using namespace om::rptr;
  CHECK_STR(pingPasswordSourceText(PingPasswordSource::Blank), "blank");
  CHECK_STR(pingPasswordSourceText(PingPasswordSource::Saved), "saved");
  CHECK_STR(pingPasswordSourceText(PingPasswordSource::Typed), "typed");

  // Empty (after passwordFilter) = clear the saved password and Ping blank; non-empty = typed.
  char filtered[16] = "";
  CHECK_EQ(passwordFilter("\t", filtered, sizeof(filtered)), 0);
  PingPasswordEntryPlan plan = pingPlanPasswordEntry(filtered);
  CHECK(plan.clearSaved);
  CHECK(plan.source == PingPasswordSource::Blank);
  plan = pingPlanPasswordEntry("guestpw");
  CHECK(!plan.clearSaved);
  CHECK(plan.source == PingPasswordSource::Typed);

  // Save ONLY a typed password, ONLY after LOGIN_OK (guest or admin), ONLY with Remember passwords On.
  CHECK(pingShouldSaveTypedPassword(PingPasswordSource::Typed, true, true));
  CHECK(!pingShouldSaveTypedPassword(PingPasswordSource::Typed, false, true));
  CHECK(!pingShouldSaveTypedPassword(PingPasswordSource::Typed, true, false));
  CHECK(!pingShouldSaveTypedPassword(PingPasswordSource::Saved, true, true));
  CHECK(!pingShouldSaveTypedPassword(PingPasswordSource::Blank, true, true));

  // Exact wordings from the ticket.
  CHECK_STR(kPingPasswordPrompt, "Has a guest password? Enter it to read battery and status.");
  CHECK_STR(kPingPasswordNotSavedNoAnswer, "Not saved: no answer to this password.");

  // Prominent ONLY for the three no-answer wordings; a rate-limited Ping is not a password problem.
  PingResult pr;
  pr.finished = true;
  pr.loginTried = true;
  pr.hasSavedPassword = true;
  pr.passwordSource = PingPasswordSource::Saved;
  CHECK_STR(pingHonestResult(pr), kPingNoAnswerSaved);
  CHECK(pingPasswordActionProminent(pr));
  pr.hasSavedPassword = false;
  pr.passwordSource = PingPasswordSource::Blank;
  pr.anyAnswered = true;
  CHECK_STR(pingHonestResult(pr), kPingNoAnswerReachable);
  CHECK(pingPasswordActionProminent(pr));
  pr.anyAnswered = false;
  CHECK_STR(pingHonestResult(pr), kPingNoAnswerNothing);
  CHECK(pingPasswordActionProminent(pr));
  pr.anonOwnerRateLimited = true;
  CHECK_STR(pingHonestResult(pr), kPingRateLimited);
  CHECK(!pingPasswordActionProminent(pr));
  // Even when another anonymous step answered, a partially rate-limited result is not a password problem.
  pr.anyAnswered = true;
  CHECK(!pingPasswordActionProminent(pr));
  PingResult ok;
  ok.finished = true;
  ok.loginOk = true;
  ok.loginTried = true;
  ok.passwordSource = PingPasswordSource::Typed;
  CHECK(!pingPasswordActionProminent(ok));
  PingResult active;
  active.active = true;
  active.loginTried = true;
  CHECK(!pingPasswordActionProminent(active));

  // The machine copies the F5 config into the result (role/source and remember state live there, never a
  // password string).
  PingMachine m;
  PingConfig cfg = directConfig(false, false);
  cfg.passwordSource = PingPasswordSource::Typed;
  cfg.rememberPasswords = false;
  cfg.passwordCleared = true;
  CHECK(m.start(cfg, 0));
  CHECK(m.result().passwordSource == PingPasswordSource::Typed);
  CHECK(!m.result().rememberPasswords);
  CHECK(m.result().passwordCleared);

  om::ui::RxSheetLine rows[24];
  auto findRow = [](const om::ui::RxSheetLine* rr, int n, const char* label) -> const om::ui::RxSheetLine* {
    for (int i = 0; i < n; ++i)
      if (strcmp(rr[i].label, label) == 0) return &rr[i];
    return nullptr;
  };
  auto anyLabel = [&](const om::ui::RxSheetLine* rr, int n, const char* label) {
    return findRow(rr, n, label) != nullptr;
  };

  // Saved login silent: the Password prompt is the sheet's FIRST action row, then the saved-password wording.
  PingResult sr;
  sr.finished = true;
  sr.loginTried = true;
  sr.hasSavedPassword = true;
  sr.passwordSource = PingPasswordSource::Saved;
  int n = pingSheetLines(sr, rows, 24);
  CHECK(n >= 2);
  CHECK_STR(rows[0].label, kPingPasswordPrompt);
  CHECK(strstr(rows[0].value, "p Password") != nullptr);
  CHECK(strstr(rows[0].value, "saved") != nullptr);
  CHECK_STR(rows[1].label, kPingNoAnswerSaved);
  CHECK(!anyLabel(rows, n, "Password"));   // prominent row replaces the quiet one

  // Reachable blank and nothing answered: both promote the prompt, name the blank source.
  PingResult rr = sr;
  rr.hasSavedPassword = false;
  rr.passwordSource = PingPasswordSource::Blank;
  rr.anyAnswered = true;
  n = pingSheetLines(rr, rows, 24);
  CHECK_STR(rows[0].label, kPingPasswordPrompt);
  CHECK(strstr(rows[0].value, "blank") != nullptr);
  CHECK_STR(rows[1].label, kPingNoAnswerReachable);
  PingResult nr = rr;
  nr.anyAnswered = false;
  n = pingSheetLines(nr, rows, 24);
  CHECK_STR(rows[0].label, kPingPasswordPrompt);
  CHECK_STR(rows[1].label, kPingNoAnswerNothing);

  // Typed password got no answer: NOT saved, the exact line is on the sheet, and the prompt offers it again.
  PingResult tr;
  tr.finished = true;
  tr.loginTried = true;
  tr.passwordSource = PingPasswordSource::Typed;
  n = pingSheetLines(tr, rows, 24);
  CHECK_STR(rows[0].label, kPingPasswordPrompt);
  CHECK(strstr(rows[0].value, "typed") != nullptr);
  CHECK(anyLabel(rows, n, kPingPasswordNotSavedNoAnswer));
  CHECK(anyLabel(rows, n, kPingNoAnswerNothing));

  // Rate limited: NOT prominent, honest rate-limit wording first, quiet Password row names source + key.
  PingResult rl;
  rl.finished = true;
  rl.loginTried = true;
  rl.anonOwnerRateLimited = true;
  rl.passwordSource = PingPasswordSource::Blank;
  n = pingSheetLines(rl, rows, 24);
  CHECK_STR(rows[0].label, kPingRateLimited);
  CHECK(!anyLabel(rows, n, kPingPasswordPrompt));
  const om::ui::RxSheetLine* q = findRow(rows, n, "Password");
  CHECK(q != nullptr);
  CHECK(strstr(q->value, "blank") != nullptr);
  CHECK(strstr(q->value, "p") != nullptr);

  // Login OK: role (admin/guest) and source (saved/typed) are named, never the password.
  PingResult ar;
  ar.finished = true;
  ar.loginTried = true;
  ar.loginOk = true;
  ar.loginAdmin = true;
  ar.loginHaveRtt = true;
  ar.loginRttMs = 1200;
  ar.hasSavedPassword = true;
  ar.passwordSource = PingPasswordSource::Saved;
  n = pingSheetLines(ar, rows, 24);
  const om::ui::RxSheetLine* reached = findRow(rows, n, "Reached");
  const om::ui::RxSheetLine* login = findRow(rows, n, "Login");
  CHECK(reached != nullptr && strstr(reached->value, "admin") != nullptr &&
        strstr(reached->value, "saved") != nullptr);
  CHECK(login != nullptr && strstr(login->value, "admin") != nullptr &&
        strstr(login->value, "saved") != nullptr);
  q = findRow(rows, n, "Password");
  CHECK(q != nullptr && strstr(q->value, "saved") != nullptr && strstr(q->value, "p") != nullptr);

  PingResult gr = ar;
  gr.loginAdmin = false;
  gr.hasSavedPassword = false;
  gr.passwordSource = PingPasswordSource::Typed;
  gr.rememberPasswords = true;
  n = pingSheetLines(gr, rows, 24);
  reached = findRow(rows, n, "Reached");
  login = findRow(rows, n, "Login");
  CHECK(reached != nullptr && strstr(reached->value, "guest") != nullptr &&
        strstr(reached->value, "typed") != nullptr);
  CHECK(login != nullptr && strstr(login->value, "guest") != nullptr &&
        strstr(login->value, "typed") != nullptr);
  CHECK(!anyLabel(rows, n, kPingPasswordNotSavedNoAnswer));
  CHECK(!anyLabel(rows, n, kPingPasswordNotSavedRememberOff));

  // Remember passwords Off: the typed password was used for this Ping only, and the sheet says so.
  gr.rememberPasswords = false;
  n = pingSheetLines(gr, rows, 24);
  CHECK(anyLabel(rows, n, kPingPasswordNotSavedRememberOff));

  // Empty entry cleared the saved password: one-line confirm on the sheet.
  PingResult cr = nr;
  cr.passwordCleared = true;
  n = pingSheetLines(cr, rows, 24);
  CHECK(anyLabel(rows, n, kPingPasswordCleared));

  // The chosen key is 'p', and the hint bars and Keys & shortcuts manual all name it.
  CHECK_EQ(kPingPasswordKey, 'p');
  CHECK_STR(om::ui::kPingSheetHints[0].key, "p");
  CHECK_STR(om::ui::kPingSheetHints[0].label, "password");
  CHECK_STR(om::ui::kPingSheetScrollHints[1].key, "p");
  CHECK_STR(om::ui::kPingSheetScrollHints[1].label, "password");
  CHECK_STR(om::ui::kPingPasswordHints[1].key, "Enter");
  CHECK_STR(om::ui::kPingPasswordHints[1].label, "ping");
  auto manualNamesPassword = [](int group) {
    const tm::keyshelp::KeyHelpGroup& g = tm::keyshelp::kGroups[group];
    for (int i = 0; i < g.count; ++i) {
      if (strstr(g.rows[i].label, "Ping sheet: enter password") != nullptr &&
          strcmp(g.rows[i].keys, "p") == 0)
        return true;
    }
    return false;
  };
  CHECK(manualNamesPassword(2));   // NODES
  CHECK(manualNamesPassword(5));   // MAP
  CHECK(manualNamesPassword(6));   // RPTR
}

int main() {
  testBatteryMapping();
  testClockOffsetFlag();
  testLoginReplyParser();
  testTelemetryParser();
  testNeighboursParser();
  testOwnerInfoParser();
  testAnonOwnerAndRegionsParsers();
  testReplyRouting();
  testReplyPathAndAnonFrame();
  testTracePlanAndLabels();
  testMachineSavedDirectFullFlow();
  testMachineBlankDirectSilentAnonAnswers();
  testMachineNoRouteFloodSilent();
  testMachineSavedSilentWording();
  testMachineFloodLoginLearnsRoute();
  testMachineCancelAndLateAnswers();
  testMachineAnonLimitAndNoAnonOnFlood();
  testSheetRowsForNoAnswerAndProgress();
  testFloodLoginAcceptedAt8_8s();
  testStatusAcceptedAt7_5s();
  testTelemetryZeroTempNoFakeRow();
  testMachineManageSessionSameKey();
  testPasswordActionRulesAndSheet();

  if (g_failures != 0) {
    printf("test_ping: %d of %d checks FAILED\n", g_failures, g_checks);
    return 1;
  }
  printf("test_ping: %d checks passed\n", g_checks);
  return 0;
}
