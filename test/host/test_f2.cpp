// SPDX-License-Identifier: MIT
// S556 round F2: permanent host tests for the repeater Ping / Trace / HEARD-label fixes.
//   B-1  strict LOGIN_OK accepts the real 13-byte record inside its 16-byte sealed block and rejects a
//        64-byte status answer and shorter frames.
//   B-3  only a complete out-and-back TRACE finishes the step; a relay's partial copy keeps waiting.
//   B-4  an empty Owner info read ("> ") is a valid empty value.
//   B-5  HEARD labels keep a legal 21-byte sender name; B-I4 resolves the sender by verified key prefix.
//   B-8  the clock offset compares the reply against OUR clock at reply arrival.
//   B-9  overlapping Manage/Ping logins to the same repeater are serialised.
//   B-10 a non-Login step never takes a login-shaped reply as a tag match.
//   B-11 flooded RPTR/Ping frames use the app's Path hash setting (1/2/3 B), not a fixed 2-byte path.
//   B-I2 a scan row can start a Ping only with its full 32-byte key; the refusal says why.
//   B-I3 the anonymous 4-per-180-s budget per key and the honest "rate limited, try again in N s" wording.
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "mc_identity.h"
#include "mc_store.h"
#include "mc_wire.h"
#include "node_ops.h"
#include "rx_log.h"
#include "rx_menu.h"
#include "rx_path.h"
#include "rptr_model.h"
#include "rptr_ping.h"
#include "rptr_wire.h"

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond)                                                        \
  do {                                                                     \
    ++g_checks;                                                            \
    if (!(cond)) {                                                         \
      ++g_failures;                                                        \
      printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);               \
    }                                                                      \
  } while (0)

#define CHECK_EQ(got, want)                                                \
  do {                                                                     \
    ++g_checks;                                                            \
    const long g_ = (long)(got), w_ = (long)(want);                        \
    if (g_ != w_) {                                                        \
      ++g_failures;                                                        \
      printf("FAIL %s:%d  %s == %s (got %ld, want %ld)\n", __FILE__, __LINE__, \
             #got, #want, g_, w_);                                         \
    }                                                                      \
  } while (0)

#define CHECK_STR(got, want)                                               \
  do {                                                                     \
    ++g_checks;                                                            \
    if (strcmp((got), (want)) != 0) {                                      \
      ++g_failures;                                                        \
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

// ---------------------------------------------------------------------------------------- B-1: sealed login
static void testSealedLoginReply() {
  using namespace om::rptr;
  uint8_t seedA[32], seedB[32];
  memset(seedA, 0x11, sizeof(seedA));
  memset(seedB, 0x22, sizeof(seedB));
  meshcore::Identity self, rep;
  CHECK(meshcore::identityFromSeed(self, seedA));
  CHECK(meshcore::identityFromSeed(rep, seedB));
  uint8_t secret[meshcore::kSecretBytes];
  CHECK(meshcore::identitySharedSecret(self, rep.pub, secret));

  // Upstream handleLoginReq returns exactly 13 bytes (MyMesh.cpp:135-144); encryptThenMAC pads to 16.
  uint8_t login[13] = {};
  putLe32(login, 1750000100u);
  login[4] = 0;    // RESP_SERVER_LOGIN_OK
  login[5] = 0;
  login[6] = 1;    // is_admin
  login[7] = 3;    // PERM_ACL_ADMIN
  login[8] = 0xAA; // random blob
  login[12] = 2;   // FIRMWARE_VER_LEVEL

  uint8_t sealed[meshcore::kMaxPayload];
  const size_t sealed_len = meshcore::sealPayload(secret, sealed, sizeof(sealed), login, sizeof(login));
  CHECK(sealed_len > 0);
  uint8_t frame[128] = {};
  frame[0] = (uint8_t)((kTypeResponse << 2) | kRouteDirect);
  frame[1] = 0;
  frame[2] = self.pub[0];   // addressed to us
  frame[3] = rep.pub[0];    // from the repeater
  memcpy(&frame[4], sealed, sealed_len);
  meshcore::View v;
  CHECK(meshcore::decode(frame, 4 + sealed_len, &v));
  uint8_t plain[meshcore::kMaxPayload];
  size_t plain_len = 0;
  CHECK(openResponse(self, rep.pub, secret, v, plain, sizeof(plain), &plain_len));
  CHECK_EQ(plain_len, 16);   // the 13-byte record in one 16-byte block

  LoginAnswer a;
  CHECK(parseLoginReplyStrict(plain, plain_len, &a));
  CHECK(a.ok && !a.legacy && a.admin);
  CHECK_EQ(a.fwLevel, 2);
  CHECK_EQ(a.permissions, 3);
  CHECK_EQ(a.clock, 1750000100u);
  CHECK(a.clockValid);
  CHECK(!parseLoginReplyStrict(plain, 12, &a));   // shorter than the record

  // A real 56-byte RepeaterStats answer has a zero battMv (USB powered) and txQueue 0: its first bytes
  // look exactly like LOGIN_OK's header, so only the 16-byte block bound keeps it out of the login parser.
  uint8_t stats[4 + om::rptr::kRepeaterStatsBytes] = {};
  putLe32(stats, 0x11223344u);
  const size_t stats_sealed = meshcore::sealPayload(secret, sealed, sizeof(sealed), stats, sizeof(stats));
  CHECK(stats_sealed > 0);
  memcpy(&frame[4], sealed, stats_sealed);
  CHECK(meshcore::decode(frame, 4 + stats_sealed, &v));
  size_t stats_plain_len = 0;
  CHECK(openResponse(self, rep.pub, secret, v, plain, sizeof(plain), &stats_plain_len));
  CHECK_EQ(stats_plain_len, 64);
  CHECK(!parseLoginReplyStrict(plain, stats_plain_len, &a));
  om::rptr::Status st;
  CHECK(parseStatusAnswer(plain, stats_plain_len, &st));   // it really is the status answer
}

// ---------------------------------------------------------------------------------- B-3: complete trace only
static size_t makeTraceFrame(uint8_t snr_hops, const uint8_t* snrs, const om::rptr::TracePlan& plan,
                             uint32_t tag, uint8_t* out, size_t cap) {
  const size_t need = 2 + (size_t)snr_hops + 9 + plan.pathBytes;
  if (need > cap) return 0;
  out[0] = (uint8_t)((0x09 << 2) | om::rptr::kRouteDirect);
  out[1] = snr_hops;
  for (uint8_t i = 0; i < snr_hops; ++i) out[2 + i] = snrs[i];
  size_t at = 2 + (size_t)snr_hops;
  putLe32(&out[at], tag);
  at += 4;
  putLe32(&out[at], 0);   // auth code
  at += 4;
  out[at++] = plan.flags;
  memcpy(&out[at], plan.path, plan.pathBytes);
  return need;
}

static bool traceNamer(const uint8_t* hash, uint8_t len, void*, char* out, size_t cap) {
  if (len == 2 && hash[0] == 0xA1 && hash[1] == 0xB2) {
    snprintf(out, cap, "Askerceva");
    return true;
  }
  if (len == 1 && hash[0] == 0xA1) {
    snprintf(out, cap, "Askerceva");
    return true;
  }
  return false;
}

static void testTracePartialRejected() {
  using namespace om::rptr;
  uint8_t target[32] = {};
  target[0] = 0x99;
  const uint8_t relay[2] = {0xA1, 0xB2};
  TracePlan plan;
  CHECK(buildOutAndBackTracePath(2, relay, 1, target, &plan));   // entries 3, pathBytes 6
  CHECK_EQ(plan.entries, 3);
  const uint32_t tag = 0x55667788u;

  // The first relay's copy: one SNR byte, payload unchanged -> NOT the answer.
  uint8_t partial[128] = {};
  const uint8_t snr1[1] = {28};
  const size_t pn = makeTraceFrame(1, snr1, plan, tag, partial, sizeof(partial));
  CHECK(pn > 0);
  meshcore::View pv;
  CHECK(meshcore::decode(partial, pn, &pv));
  CHECK(!pingTracePathComplete(pv, tag, plan));
  CHECK(pingTraceIsPartialCopy(pv, tag, plan));
  PingTrace tr;
  CHECK(!parsePingTraceAnswer(pv, tag, plan, "Krim", traceNamer, nullptr, -71, &tr));

  // The complete out-and-back copy: three SNR bytes -> all 4 legs.
  uint8_t full[128] = {};
  const uint8_t snrs[3] = {28, 46, 8};
  const size_t fn = makeTraceFrame(3, snrs, plan, tag, full, sizeof(full));
  CHECK(fn > 0);
  meshcore::View fv;
  CHECK(meshcore::decode(full, fn, &fv));
  CHECK(pingTracePathComplete(fv, tag, plan));
  CHECK(!pingTraceIsPartialCopy(fv, tag, plan));
  CHECK(parsePingTraceAnswer(fv, tag, plan, "Krim", traceNamer, nullptr, -71, &tr));
  CHECK(tr.valid);
  CHECK_EQ(tr.entries, 3);
  CHECK_EQ(tr.totalSegments, 4);
  CHECK_EQ(tr.count, 4);
  CHECK_STR(tr.seg[0].label, "us -> Askerceva");
  CHECK_STR(tr.seg[1].label, "Askerceva -> Krim");
  CHECK_STR(tr.seg[2].label, "Krim -> Askerceva");
  CHECK_STR(tr.seg[3].label, "Askerceva -> us");
  CHECK_EQ(tr.seg[0].snr4, 28);
  CHECK_EQ(tr.seg[1].snr4, 46);
  CHECK_EQ(tr.seg[2].snr4, 8);

  // A partial copy with the WRONG tag is not ours at all.
  CHECK(!pingTraceIsPartialCopy(pv, tag + 1, plan));
}

// ---------------------------------------------------------------------------------------- B-4: empty owner
static void testEmptyOwnerRead() {
  using namespace om::rptr;
  Settings s;
  snprintf(s.owner, sizeof(s.owner), "Old owner");
  s.ownerOk = true;
  // CommonCLI.cpp:730-739: an empty owner_info is answered exactly "> ".
  CHECK(settingsApplyRead(&s, kCliGetOwner, "> "));
  CHECK(s.ownerOk);
  CHECK_STR(s.owner, "");
  CHECK(settingsApplyRead(&s, kCliGetOwner, "> New owner"));
  CHECK_STR(s.owner, "New owner");
  // A non-prefix line is still not a value and never clears the row.
  CHECK(!settingsApplyRead(&s, kCliGetOwner, "Error, bad"));
  CHECK(!settingsApplyRead(&s, kCliGetOwner, ""));
  CHECK_STR(s.owner, "New owner");
  // The strict prefix stays strict for the other reads.
  char v[16];
  CHECK(!cliStripPrefix("> ", v, sizeof(v)));
  Settings s2;
  CHECK(!settingsApplyRead(&s2, kCliGetName, "> "));
}

// ------------------------------------------------------------------------------------ B-8: clock at reply
static om::rptr::PingConfig baseConfig(bool saved) {
  om::rptr::PingConfig c;
  memset(c.key, 0x42, sizeof(c.key));
  snprintf(c.name, sizeof(c.name), "RPT-Test");
  c.routeKnown = true;
  c.outPathLen = 0;
  c.hasSavedPassword = saved;
  c.directHashBytes = 1;
  c.ourEpoch = 1750000000u;
  c.ourClockPlausible = true;
  c.ourClockTrustworthy = true;
  return c;
}

static om::rptr::LoginAnswer okLogin(uint32_t clock) {
  om::rptr::LoginAnswer a;
  a.ok = true;
  a.admin = true;
  a.permissions = 3;
  a.fwLevel = 2;
  a.clock = clock;
  a.clockValid = true;
  return a;
}

static void testClockOffsetAtReplyTime() {
  using namespace om::rptr;
  // Login reply arrives 6.25 s after the Ping started: OUR clock then is 1750000006, so the repeater's
  // 1750000100 is +94 s (the old fixed-at-start compare said +100 s).
  PingMachine m;
  PingConfig cfg = baseConfig(true);
  CHECK(m.start(cfg, 1000));
  m.noteSent(1, 1000);
  CHECK(m.onLoginReply(okLogin(1750000100u), -71, true, 7250));
  CHECK_STR(m.result().clock.text, "+94 s");

  // S556 F8: Anonymous OWNER answered 32 s into the Ping after two login timeouts (2 x kPingLoginTimeoutMs).
  PingMachine m2;
  PingConfig cfg2 = baseConfig(false);
  CHECK(m2.start(cfg2, 0));
  m2.noteSent(1, 0);
  CHECK(m2.onTimeout(kPingLoginTimeoutMs) == true);   // direct -> flood retry
  m2.noteSent(2, kPingLoginTimeoutMs);
  const uint32_t anonAt = 2u * kPingLoginTimeoutMs;
  CHECK(m2.onTimeout(anonAt) == false);
  CHECK(m2.step() == PingStep::AnonOwner && m2.needsSend());
  m2.noteSent(3, anonAt);
  AnonOwner ao;
  ao.valid = true;
  ao.clock = 1750000100u;
  ao.clockValid = true;
  snprintf(ao.name, sizeof(ao.name), "RPT-Test");
  CHECK(m2.onAnonOwnerReply(ao, 32000));
  // ourEpoch at 32 s = 1750000032 -> +68 s.
  CHECK_STR(m2.result().clock.text, "+68 s");
}

// ------------------------------------------------------------------ B-9: overlapping logins are serialised
static void testLoginSerialization() {
  using namespace om::rptr;
  CHECK(pingLoginMaySend(false));
  CHECK(!pingLoginMaySend(true));
  CHECK(sessionLoginMaySend(false));
  CHECK(!sessionLoginMaySend(true));
  // The reply routing rule still sends a login answer to the session while it is logging in.
  CHECK(routePingReplyEx(true, false, true, true, true, true) == PingReplyOwner::Session);
}

// -------------------------------------------------------------------------- B-10: login shape not a tag match
static void testStepMatchingRejectsLoginShape() {
  using namespace om::rptr;
  const uint32_t tag = 1750000100u;   // e.g. our epoch-second status tag
  CHECK(pingReplyMatchesStep(true, PingStep::Status, false, tag, tag));
  CHECK(!pingReplyMatchesStep(true, PingStep::Status, true, tag, tag));   // login-shaped, same tag
  CHECK(!pingReplyMatchesStep(true, PingStep::Status, false, tag + 1, tag));
  CHECK(pingReplyMatchesStep(true, PingStep::Login, true, 0, 0));
  CHECK(!pingReplyMatchesStep(true, PingStep::Login, false, tag, tag));
  CHECK(!pingReplyMatchesStep(true, PingStep::Trace, false, tag, tag));
  CHECK(!pingReplyMatchesStep(false, PingStep::Status, false, tag, tag));

  // B-1 + B-10 interaction: a real zero-neighbour answer is only 16 bytes of block-padded zeros and
  // also fits LOGIN_OK's shape. It parses as the Neighbours answer, so it must stay the step's answer;
  // a login reply's random blob makes it fail the Neighbours shape (block padding is zeros), so a
  // login-shaped reply is still routed as a login.
  uint8_t nb0[16] = {};
  putLe32(nb0, tag);
  Neighbours nb;
  CHECK(parseNeighboursAnswer(nb0, sizeof(nb0), tag, 4, nullptr, nullptr, &nb));
  CHECK(nb.valid && nb.total == 0 && nb.results == 0);
  LoginAnswer la;
  CHECK(parseLoginReplyStrict(nb0, sizeof(nb0), &la));   // the collision this precedence rule solves
  CHECK(!pingReplyIsLoginForStep(true, PingStep::Neighbours, tag, tag, true));
  uint8_t login16[16] = {};
  putLe32(login16, tag);
  login16[8] = 0xAA;   // the random blob a LOGIN_OK carries where the padding would be
  login16[12] = 2;
  CHECK(!parseNeighboursAnswer(login16, sizeof(login16), tag, 4, nullptr, nullptr, &nb));
  CHECK(parseLoginReplyStrict(login16, sizeof(login16), &la));
  CHECK(pingReplyIsLoginForStep(true, PingStep::Neighbours, tag, tag, false));
  CHECK(pingReplyIsLoginForStep(true, PingStep::Login, tag, tag, false));

  // A Ping waiting for Status keeps waiting when a login-shaped reply with the same clock/tag arrives.
  PingMachine m;
  PingConfig cfg = baseConfig(true);
  CHECK(m.start(cfg, 1000));
  m.noteSent(1, 1000);
  CHECK(m.onLoginReply(okLogin(tag), -70, true, 1500));
  CHECK(m.step() == PingStep::Status);
  m.noteSent(tag, 1500);   // request tag happens to equal the repeater clock
  CHECK(!pingReplyMatchesStep(true, PingStep::Status, true, tag, m.expectedTag()));
  CHECK(m.waiting());
  Status st;
  st.valid = true;
  st.battMv = 4110;
  st.uptimeSec = 60;
  CHECK(pingReplyMatchesStep(true, PingStep::Status, false, tag, m.expectedTag()));
  CHECK(m.onStatusReply(st, 1600));
  CHECK(m.step() == PingStep::Telemetry);
}

// ------------------------------------------------------------- B-5 / B-I4: HEARD label and sender by key
static int addContact(om::mc::ContactStore& s, const uint8_t pub[32], uint8_t type, const char* name) {
  if (s.c == nullptr || s.count >= s.cap) return -1;
  const int idx = (int)s.count++;
  om::mc::Contact& c = s.c[idx];
  c = om::mc::Contact{};
  memcpy(c.pub, pub, 32);
  c.type = type;
  snprintf(c.name, sizeof(c.name), "%s", name);
  return idx;
}

static void testHeardSenderLabelAndKey() {
  using namespace om;
  // B-5: a legal 21-byte name is not truncated into the HEARD row any more.
  const char* longName = "SI-LJ-Trnovo-II-22chx";
  CHECK(mc::kRxLabelBytes >= 32);
  mc::RxLog log;
  mc::RxRow row;
  row.fp = 0x12345678u;
  row.kind = (uint8_t)mc::RxKind::Msg;
  row.type = meshcore::kTypeGrpTxt;
  CHECK(mc::rxLogPush(log, row, 1000));
  CHECK(mc::rxLogAnnotate(log, row.fp, (uint8_t)mc::RxKind::Msg, longName));
  const mc::RxRow* got = mc::rxLogAt(log, 0);
  CHECK(got != nullptr);
  if (got != nullptr) CHECK_STR(got->label, longName);

  mc::ContactStore cs;
  uint8_t k0[32], k1[32];
  for (int i = 0; i < 32; ++i) {
    k0[i] = (uint8_t)(0x10 + i);
    k1[i] = (uint8_t)(0x80 + i);
  }
  const int i0 = addContact(cs, k0, (uint8_t)mc::NodeType::Repeater, longName);
  CHECK_EQ(i0, 0);
  CHECK_EQ(mc::rxPathSenderNode(cs, got != nullptr ? got->label : ""), 0);
  // A 32-byte Details "From" field shows the full 31-char maximum (S556 B-5).
  CHECK(sizeof(((om::ui::RxDetailInfo*)0)->from) >= 32);

  // B-I4: a keyed row (DM/advert) resolves by the verified key prefix, not the name copy.
  mc::RxLog log2;
  mc::RxRow dm;
  dm.fp = 0xCAFEBABEu;
  dm.kind = (uint8_t)mc::RxKind::Dm;
  CHECK(mc::rxLogPush(log2, dm, 1000));
  CHECK(mc::rxLogAnnotateSender(log2, dm.fp, (uint8_t)mc::RxKind::Dm, "Old Name", k0, 4));
  const mc::RxRow* dr = mc::rxLogAt(log2, 0);
  CHECK(dr != nullptr);
  if (dr != nullptr) {
    CHECK_EQ(dr->sender_key_len, 4);
    CHECK(memcmp(dr->sender_key, k0, 4) == 0);
    // The contact is renamed and a DIFFERENT contact takes the old name: the keyed row still finds k0.
    snprintf(cs.c[i0].name, sizeof(cs.c[i0].name), "%s", "Renamed");
    addContact(cs, k1, (uint8_t)mc::NodeType::Chat, "Old Name");
    CHECK_EQ(mc::rxPathSenderNode(cs, dr->sender_key, dr->sender_key_len, dr->label), i0);
    // A key that no contact carries resolves to nobody even when the label matches a contact.
    const uint8_t unknown[4] = {0xEE, 0xEE, 0xEE, 0xEE};
    CHECK_EQ(mc::rxPathSenderNode(cs, unknown, 4, "Renamed"), -1);
    // No key (a group text): the exact-name rule still applies, unique only.
    CHECK_EQ(mc::rxPathSenderNode(cs, nullptr, 0, "Renamed"), i0);
    CHECK_EQ(mc::rxPathSenderNode(cs, nullptr, 0, "Old Name"), 1);   // only the new contact carries it now
  }
}

// ------------------------------------------------------------------------ B-11: flood path hash setting
static void testFloodPathHashSetting() {
  using namespace om::rptr;
  CHECK_EQ(floodPathLen(1), 0x00);
  CHECK_EQ(floodPathLen(2), 0x40);
  CHECK_EQ(floodPathLen(3), 0x80);
  CHECK_EQ(floodPathLen(0), 0xFF);
  CHECK_EQ(floodPathLen(4), 0xFF);

  uint8_t seedA[32], seedB[32];
  memset(seedA, 0x01, sizeof(seedA));
  memset(seedB, 0x02, sizeof(seedB));
  meshcore::Identity self, dest;
  CHECK(meshcore::identityFromSeed(self, seedA));
  CHECK(meshcore::identityFromSeed(dest, seedB));
  uint8_t secret[meshcore::kSecretBytes];
  CHECK(meshcore::identitySharedSecret(self, dest.pub, secret));
  const uint32_t tag = 0x11223344u;
  uint8_t frame[256];

  for (uint8_t h = 1; h <= 3; ++h) {
    const uint8_t want = floodPathLen(h);
    size_t n = buildLogin(self, dest.pub, secret, 1750000000u, "pw", nullptr, 0, frame, sizeof(frame), h);
    CHECK(n > 0);
    CHECK_EQ(frame[0], (uint8_t)((kTypeAnonReq << 2) | kRouteFlood));
    CHECK_EQ(frame[1], want);
    meshcore::View v;
    CHECK(meshcore::decode(frame, n, &v));

    n = buildStatusRequest(self, dest.pub, secret, tag, 1, nullptr, 0, frame, sizeof(frame), h);
    CHECK(n > 0);
    CHECK_EQ(frame[1], want);
    CHECK(meshcore::decode(frame, n, &v));

    n = buildTelemetryRequest(self, dest.pub, secret, tag, 1, nullptr, 0, frame, sizeof(frame), h);
    CHECK(n > 0);
    CHECK_EQ(frame[1], want);

    n = buildNeighboursRequest(self, dest.pub, secret, tag, 3, 0, 2, 4, 1, nullptr, 0, frame, sizeof(frame), h);
    CHECK(n > 0);
    CHECK_EQ(frame[1], want);

    n = buildOwnerInfoRequest(self, dest.pub, secret, tag, 1, nullptr, 0, frame, sizeof(frame), h);
    CHECK(n > 0);
    CHECK_EQ(frame[1], want);

    n = buildCli(self, dest.pub, secret, 1750000000u, "get name", nullptr, 0, frame, sizeof(frame), h);
    CHECK(n > 0);
    CHECK_EQ(frame[1], want);
    CHECK(meshcore::decode(frame, n, &v));

    // The Nodes-menu status Ping reuses the same REQ builder; its flood follows the same setting.
    n = om::ops::buildPingFrame(self, dest.pub, secret, tag, 1, nullptr, 0, frame, sizeof(frame), h);
    CHECK(n > 0);
    CHECK_EQ(frame[1], want);
    CHECK(meshcore::decode(frame, n, &v));
  }
  // Invalid settings are refused, never silently turned into another hash size.
  CHECK_EQ(buildLogin(self, dest.pub, secret, 1, "pw", nullptr, 0, frame, sizeof(frame), 0), 0);
  CHECK_EQ(buildStatusRequest(self, dest.pub, secret, tag, 1, nullptr, 0, frame, sizeof(frame), 4), 0);
  CHECK_EQ(om::ops::buildPingFrame(self, dest.pub, secret, tag, 1, nullptr, 0, frame, sizeof(frame), 0), 0);
  // A DIRECT frame still copies the stored path_len byte and ignores the flood setting.
  const uint8_t path[2] = {0xAB, 0xCD};
  const size_t d = buildStatusRequest(self, dest.pub, secret, tag, 1, path, 0x41, frame, sizeof(frame), 3);
  CHECK(d > 0);
  CHECK_EQ(frame[1], 0x41);
}

// ----------------------------------------------------------------------- B-I2: scan row Ping gate
static void testFoundPingGate() {
  using namespace om::rptr;
  char msg[96] = "";
  CHECK_EQ(pingFoundKeyNotice(32, msg, sizeof(msg)), 1);
  CHECK_EQ(msg[0], '\0');
  CHECK_EQ(pingFoundKeyNotice(31, msg, sizeof(msg)), 0);
  CHECK_STR(msg, "Ping needs the full key: this row has 31 of 32 bytes");
  CHECK_EQ(pingFoundKeyNotice(6, msg, sizeof(msg)), 0);
  CHECK_STR(msg, "Ping needs the full key: this row has 6 of 32 bytes");

  // The scan list keeps the full 32-byte key when the answer carries it (B-I2's precondition).
  FoundList fl;
  fl.begin(0x12345678u, 100);
  uint8_t full[32];
  for (int i = 0; i < 32; ++i) full[i] = (uint8_t)(0x40 + i);
  const AddOutcome a = fl.addAnswer(full, 32, "RPT-Full", false, true, 12, true, -70, 0, 1000);
  CHECK(a.at >= 0);
  if (a.at >= 0) {
    CHECK_EQ(fl.rows[a.at].keyLen, 32);
    CHECK(memcmp(fl.rows[a.at].key, full, 32) == 0);
  }
  uint8_t shortk[6] = {0x50, 0x51, 0x52, 0x53, 0x54, 0x55};   // a different row: prefix-only answer
  const AddOutcome b = fl.addAnswer(shortk, 6, "RPT-Short", false, true, 8, false, 0, 0, 1000);
  CHECK(b.at >= 0);
  if (b.at >= 0) CHECK_EQ(fl.rows[b.at].keyLen, 6);
}

// ------------------------------------------------------------------------ B-I3: anonymous budget
static void testAnonBudgetAndWording() {
  using namespace om::rptr;
  AnonBudget b{};
  uint8_t k1[32], k2[32];
  memset(k1, 0x11, sizeof(k1));
  memset(k2, 0x22, sizeof(k2));
  uint32_t wait = 0;
  CHECK(b.canSend(k1, 1000, &wait));
  CHECK_EQ(wait, 0);
  b.noteSent(k1, 1000);
  b.noteSent(k1, 2000);
  b.noteSent(k1, 3000);
  b.noteSent(k1, 4000);
  // 5th request inside 180 s is known to be refused: do not send, say how long to wait.
  CHECK(!b.canSend(k1, 5000, &wait));
  CHECK_EQ(wait, 176);   // 1000 + 180000 - 5000 = 176000 ms -> 176 s
  CHECK_EQ(b.waitSeconds(k1, 5000), 176);
  // Per key: another repeater's budget is untouched.
  CHECK(b.canSend(k2, 5000, &wait));
  CHECK_EQ(wait, 0);
  // The oldest slot expires at exactly 180 s after it was sent.
  CHECK(!b.canSend(k1, 180999, &wait));
  CHECK_EQ(wait, 1);
  CHECK(b.canSend(k1, 181000, &wait));
  CHECK_EQ(wait, 0);

  // The Ping machine marks a refused anonymous step rate-limited and keeps "no answer" out of the sheet.
  PingMachine m;
  PingConfig cfg = baseConfig(false);
  CHECK(m.start(cfg, 0));
  m.noteSent(1, 0);
  // S556 F8: the two login waits are kPingLoginTimeoutMs each.
  CHECK(m.onTimeout(kPingLoginTimeoutMs) == true);   // direct -> flood retry
  m.noteSent(2, kPingLoginTimeoutMs);
  const uint32_t anonAt = 2u * kPingLoginTimeoutMs;
  CHECK(m.onTimeout(anonAt) == false);
  CHECK(m.step() == PingStep::AnonOwner && m.needsSend());
  CHECK(m.onAnonRateLimited(176, anonAt));
  CHECK(m.step() == PingStep::AnonRegions && m.needsSend());
  CHECK(m.result().anonOwnerRateLimited);
  CHECK_EQ(m.result().anonOwnerRetrySec, 176);
  CHECK(!m.result().anonOwnerTried);   // nothing was sent, so it is not a "tried and silent" step
  CHECK_EQ(m.result().packets, 2);     // only the two logins went on the air
  CHECK(m.onAnonRateLimited(175, anonAt));
  CHECK(m.result().anonRegionsRateLimited);
  CHECK_EQ(m.result().anonRegionsRetrySec, 175);
  CHECK(!m.result().anonRegionsTried);
  CHECK_EQ(m.result().packets, 2);
  CHECK(m.step() == PingStep::Trace && m.needsSend());
  CHECK(m.prepareTrace(anonAt));
  m.noteSent(9, anonAt);
  CHECK(m.onTimeout(anonAt + m.tracePlan().timeoutMs) == false);
  CHECK(m.phase() == PingPhase::Done);
  CHECK_STR(pingHonestResult(m.result()), kPingRateLimited);

  om::ui::RxSheetLine rows[24];
  const int n = pingSheetLines(m.result(), rows, 24);
  bool saw_owner = false, saw_regions = false;
  for (int i = 0; i < n; ++i) {
    if (strcmp(rows[i].label, "Owner info") == 0) {
      saw_owner = true;
      CHECK_STR(rows[i].value, "rate limited, try again in 176 s");
    }
    if (strcmp(rows[i].label, "Regions") == 0) {
      saw_regions = true;
      CHECK_STR(rows[i].value, "rate limited, try again in 175 s");
    }
  }
  CHECK(saw_owner && saw_regions);

  // Not an anonymous Send step: the method refuses without changing the machine.
  PingMachine m2;
  CHECK(m2.start(baseConfig(true), 0));
  CHECK(!m2.onAnonRateLimited(10, 0));
}

// S556: LOGIN_OK's permissions byte may carry any bits above the role. Upstream keeps them (setperm,
// ClientACL.cpp:139 applyPermissions; login only replaces the role, MyMesh.cpp:122-123) and sends the whole
// byte (MyMesh.cpp:140). The low two bits are the role (PERM_ACL_ROLE_MASK, ClientACL.h:7; isAdmin() at
// ClientACL.h:41). Relaxing that byte must not let a zero-neighbour or status answer pose as a login.
static void testLoginPermissionsAboveRoleAndStepMatching() {
  using namespace om::rptr;
  const uint32_t tag = 1750000100u;

  uint8_t login[16] = {};
  putLe32(login, tag);
  login[4] = 0;
  login[5] = 0;
  login[6] = 1;
  login[7] = 0xFF;   // role admin (3) plus every upper bit an admin could have set
  login[8] = 0xAA;
  login[12] = 2;
  LoginAnswer la;
  CHECK(parseLoginReplyStrict(login, sizeof(login), &la));
  CHECK(la.ok && !la.legacy);
  CHECK(la.admin);                        // role bits 11 = PERM_ACL_ADMIN
  CHECK_EQ(la.permissions, 0xFF);         // kept as sent
  CHECK_EQ(la.permissions & 0x03, 3u);    // the role is the low two bits
  CHECK_EQ(la.fwLevel, 2);

  // A byte with only upper bits: guest role, even if the is_admin byte says 1. Role comes from the low bits.
  login[7] = 0xFC;
  login[6] = 1;
  CHECK(parseLoginReplyStrict(login, sizeof(login), &la));
  CHECK(!la.admin);
  CHECK_EQ(la.permissions, 0xFC);

  // The other checks are still kept: length 13..16, plain[4], plain[5], plain[6]<=1.
  uint8_t rec[17] = {};
  putLe32(rec, tag);
  rec[6] = 1;
  rec[7] = 0x07;
  rec[12] = 2;
  CHECK(parseLoginReplyStrict(rec, 13, &la));
  CHECK(!parseLoginReplyStrict(rec, 12, &la));
  CHECK(!parseLoginReplyStrict(rec, 17, &la));
  rec[6] = 2;
  CHECK(!parseLoginReplyStrict(rec, 13, &la));
  rec[6] = 0;
  rec[4] = 1;
  CHECK(!parseLoginReplyStrict(rec, 13, &la));
  rec[4] = 0;
  rec[5] = 1;
  CHECK(!parseLoginReplyStrict(rec, 13, &la));

  // Zero-neighbour answer: 16 bytes of tag + zeros is BOTH a valid Neighbours answer and login-shaped.
  uint8_t nb0[16] = {};
  putLe32(nb0, tag);
  Neighbours nb;
  CHECK(parseNeighboursAnswer(nb0, sizeof(nb0), tag, 4, nullptr, nullptr, &nb));
  CHECK(nb.valid && nb.total == 0 && nb.results == 0);
  CHECK(parseLoginReplyStrict(nb0, sizeof(nb0), &la));   // still login-shaped
  // ...but it parses as the waiting Neighbours answer, so F2's rule keeps it out of the login path.
  CHECK(!pingReplyIsLoginForStep(true, PingStep::Neighbours, tag, tag, true));
  CHECK(pingReplyMatchesStep(true, PingStep::Neighbours, false, tag, tag));

  // A real login with upper permission bits is NOT a Neighbours answer (random blob where padding must be 0).
  uint8_t login16[16] = {};
  putLe32(login16, tag);
  login16[6] = 1;
  login16[7] = 0x07;
  login16[8] = 0xAA;
  login16[12] = 2;
  CHECK(parseLoginReplyStrict(login16, sizeof(login16), &la));
  CHECK(!parseNeighboursAnswer(login16, sizeof(login16), tag, 4, nullptr, nullptr, &nb));
  CHECK(pingReplyIsLoginForStep(true, PingStep::Neighbours, tag, tag, false));

  // Status answer: 4 + 56 B stats -> 64 B padded, still never a login (block bound), and the Status step
  // takes it as its own tag-bearing answer, not as a login.
  uint8_t status64[64] = {};
  putLe32(status64, tag);
  Status st;
  CHECK(parseStatusAnswer(status64, sizeof(status64), &st));
  CHECK(!parseLoginReplyStrict(status64, sizeof(status64), &la));
  CHECK(!pingReplyIsLoginForStep(false, PingStep::Status, tag, tag, true));
  CHECK(pingReplyMatchesStep(true, PingStep::Status, false, tag, tag));
  CHECK(!pingReplyMatchesStep(true, PingStep::Status, true, tag, tag));
}

int main() {
  testSealedLoginReply();
  testTracePartialRejected();
  testEmptyOwnerRead();
  testClockOffsetAtReplyTime();
  testLoginSerialization();
  testStepMatchingRejectsLoginShape();
  testLoginPermissionsAboveRoleAndStepMatching();
  testHeardSenderLabelAndKey();
  testFloodPathHashSetting();
  testFoundPingGate();
  testAnonBudgetAndWording();

  if (g_failures != 0) {
    printf("test_f2: %d of %d checks FAILED\n", g_failures, g_checks);
    return 1;
  }
  printf("test_f2: %d checks passed\n", g_checks);
  return 0;
}
