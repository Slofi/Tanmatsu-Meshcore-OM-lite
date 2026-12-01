// SPDX-License-Identifier: MIT
// Host tests for RPTR part 1 (S514/EST-453). The expected frames are NOT produced by this code: they came from
// an independent Python oracle (PyNaCl X25519 + cryptography AES-128-ECB + hashlib/hmac), run 2026-11-19:
//
//   self = 00..1f, A = 20..3f, secret = X25519(sk(self), pk(A))
//   seal = HMAC-SHA256(secret, ct)[:2] + AES-128-ECB(secret[:16]) over the zero-padded plaintext
//   scan        = b"\x2e\x00\x80\x04" + LE32(0x11223344) + LE32(0)
//   login flood = b"\x1d\x40" + A.pub[0] + self.pub + seal(secret, LE32(1750000000)+b"s3cret")
//   login dir   = b"\x1e\x41\xab\xcd" + A.pub[0] + self.pub + seal(...)
//   status req  = b"\x01\x40" + A.pub[0] + self.pub[0] + seal(secret, LE32(0x55667788)+b"\x01"+b"\0"*4+LE32(0xaabbccdd))
//
// The reply frames below were built by the SAME oracle from the layouts in rptr_wire.h; the parsers must
// recover every field. Then a junk pass feeds arbitrary bytes straight into the parsers (also under ASan).
#include <initializer_list>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "mc_dm.h"        // EST-470: the CLI answer IS a TXT_MSG, so the DM codec opens it too
#include "mc_identity.h"
#include "mc_wire.h"
#include "rptr_model.h"
#include "rptr_ping.h"   // S527 rA: the separate ping slot's routing rule
#include "rptr_wire.h"

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                        \
    do {                                                                   \
        g_checks++;                                                        \
        if (!(cond)) {                                                     \
            g_failures++;                                                  \
            printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);         \
        }                                                                  \
    } while (0)

#define CHECK_EQ(got, want)                                                        \
    do {                                                                           \
        g_checks++;                                                                \
        const long g_ = (long)(got), w_ = (long)(want);                            \
        if (g_ != w_) {                                                            \
            g_failures++;                                                          \
            printf("FAIL %s:%d  %s == %s (got %ld, want %ld)\n", __FILE__, __LINE__, \
                   #got, #want, g_, w_);                                           \
        }                                                                          \
    } while (0)

#define CHECK_STR(got, want)                                                       \
    do {                                                                           \
        g_checks++;                                                                \
        if (strcmp((got), (want)) != 0) {                                          \
            g_failures++;                                                          \
            printf("FAIL %s:%d  got \"%s\" want \"%s\"\n", __FILE__, __LINE__, (got), \
                   (want));                                                        \
        }                                                                          \
    } while (0)

size_t fromHex(uint8_t* out, size_t out_size, const char* hex) {
    const size_t n = strlen(hex) / 2;
    if (n > out_size) return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned v = 0;
        if (sscanf(&hex[2 * i], "%2x", &v) != 1) return 0;
        out[i] = (uint8_t)v;
    }
    return n;
}

const char* kSelfPub = "03a107bff3ce10be1d70dd18e74bc09967e4d6309ba50d5f1ddc8664125531b8";
const char* kAPub = "29acbae141bccaf0b22e1a94d34d0bc7361e526d0bfe12c89794bc9322966dd7";
const char* kSecret = "f6f92efb32945aff683324a1c984c5001f46aaea513f3453138d740b3a604b7d";
const char* kScan = "2e0080044433221100000000";
const char* kLoginFlood =
    "1d402903a107bff3ce10be1d70dd18e74bc09967e4d6309ba50d5f1ddc8664125531b8f2064e35f37904c5aedb666f68099c6444a9";
const char* kLoginDirect =
    "1e41abcd2903a107bff3ce10be1d70dd18e74bc09967e4d6309ba50d5f1ddc8664125531b8f2064e35f37904c5aedb666f68099c6444a9";
const char* kStatusReq = "01402903ab505b407f6713eb8db86bf8cfeadcb07b74";
const char* kLoginReply = "05400329e0cab8197bf8aaa60e49a47bb4270beed44e";
const char* kStatusReply =
    "054003297cfcb3e931bc94bb85959c0ea873f9f834fe45cb674dcdb0001fb219a2a66bdf655e37e91ab97cde76e657a3cfeabaff641d8bcd96ba498e6a91428cbdb55411563f";

meshcore::Identity g_self;
uint8_t g_a[32];
uint8_t g_secret[32];

void load() {
    uint8_t seed[32];
    for (size_t i = 0; i < sizeof(seed); i++) seed[i] = (uint8_t)i;
    CHECK(meshcore::identityFromSeed(g_self, seed));
    CHECK(fromHex(g_a, sizeof(g_a), kAPub) == 32);
    CHECK(meshcore::identitySharedSecret(g_self, g_a, g_secret));
}

bool frameEquals(const uint8_t* frame, size_t len, const char* hex) {
    uint8_t want[128];
    const size_t n = fromHex(want, sizeof(want), hex);
    return n == len && memcmp(frame, want, n) == 0;
}

// ------------------------------------------------------------------------------------------------- tests
void testScanFrame() {
    uint8_t frame[32];
    const size_t n = om::rptr::buildScan(0x11223344u, frame, sizeof(frame));
    CHECK_EQ(n, 12);
    CHECK(frameEquals(frame, n, kScan));
    CHECK_EQ(om::rptr::buildScan(1, frame, 11), 0);   // too small: no partial frame
}

void testLoginFrames() {
    uint8_t frame[128];
    size_t n = om::rptr::buildLogin(g_self, g_a, g_secret, 1750000000u, "s3cret", nullptr, 0, frame,
                                    sizeof(frame));
    CHECK_EQ(n, 53);
    CHECK(frameEquals(frame, n, kLoginFlood));
    const uint8_t path[2] = {0xAB, 0xCD};
    n = om::rptr::buildLogin(g_self, g_a, g_secret, 1750000000u, "s3cret", path, 0x41, frame, sizeof(frame));
    CHECK(frameEquals(frame, n, kLoginDirect));
    // An empty password never goes on the air; an over-long one is cut at 15, as upstream does.
    CHECK_EQ(om::rptr::buildLogin(g_self, g_a, g_secret, 1, "", nullptr, 0, frame, sizeof(frame)), 0);
    n = om::rptr::buildLogin(g_self, g_a, g_secret, 1, "0123456789abcdefghij", nullptr, 0, frame,
                             sizeof(frame));
    CHECK_EQ(n, 2 + 1 + 32 + 32 + 2);   // 4+15 bytes rounds to 32 bytes of ciphertext
}

void testStatusRequestFrame() {
    uint8_t frame[64];
    const size_t n = om::rptr::buildStatusRequest(g_self, g_a, g_secret, 0x55667788u, 0xAABBCCDDu, nullptr,
                                                  0, frame, sizeof(frame));
    CHECK_EQ(n, 22);
    CHECK(frameEquals(frame, n, kStatusReq));
}

void testScanAnswer() {
    // [0x90|type 2][snr in x4][tag][full key]
    uint8_t frame[2 + 6 + 32];
    meshcore::View v;
    frame[0] = 0x2E;
    frame[1] = 0x00;
    frame[2] = 0x92;
    frame[3] = 0x1B;   // 27 x4 = 6.75 dB
    frame[4] = 0x44;
    frame[5] = 0x33;
    frame[6] = 0x22;
    frame[7] = 0x11;
    memcpy(&frame[8], g_a, 32);
    CHECK(meshcore::decode(frame, sizeof(frame), &v));
    om::rptr::Found f;
    // S525: the third argument is OUR receive signal in dBm, not an SNR x4.
    CHECK(om::rptr::parseScanAnswer(v, 0x11223344u, -37, &f));
    CHECK(memcmp(f.prefix, g_a, 6) == 0);
    CHECK_EQ(f.keyLen, 32);
    CHECK(memcmp(f.key, g_a, 32) == 0);
    CHECK_EQ(f.snrIn4, 27);          // the repeater's own SNR of us: theirs, real, kept
    CHECK(f.hasSignal);
    CHECK_EQ(f.signalDbm, -37);      // ours, in dBm
    CHECK_EQ(f.hops, 0);
    CHECK(!om::rptr::parseScanAnswer(v, 0x11223345u, 0, &f));   // another scan
    // A non-repeater answer is not ours.
    frame[2] = 0x91;
    CHECK(meshcore::decode(frame, sizeof(frame), &v));
    CHECK(!om::rptr::parseScanAnswer(v, 0x11223344u, 0, &f));
}

void testLoginReply() {
    uint8_t raw[128];
    const size_t n = fromHex(raw, sizeof(raw), kLoginReply);
    meshcore::View v;
    CHECK(meshcore::decode(raw, n, &v));
    uint8_t plain[128];
    size_t plain_len = 0;
    CHECK(om::rptr::openResponse(g_self, g_a, g_secret, v, plain, sizeof(plain), &plain_len));
    om::rptr::LoginAnswer a;
    CHECK(om::rptr::parseLoginAnswer(plain, plain_len, &a));
    CHECK(a.ok);
    CHECK(!a.legacy);
    CHECK(a.admin);
    CHECK_EQ(a.permissions, 3);
    CHECK_EQ(a.fwLevel, 7);
    CHECK_EQ(a.clock, 1750000100u);
    CHECK(a.clockValid);
    // Another secret must not open it.
    uint8_t other[32] = {0};
    CHECK(!om::rptr::openResponse(g_self, g_a, other, v, plain, sizeof(plain), &plain_len));
}

void testStatusReply() {
    uint8_t raw[256];
    const size_t n = fromHex(raw, sizeof(raw), kStatusReply);
    meshcore::View v;
    CHECK(meshcore::decode(raw, n, &v));
    uint8_t plain[256];
    size_t plain_len = 0;
    CHECK(om::rptr::openResponse(g_self, g_a, g_secret, v, plain, sizeof(plain), &plain_len));
    om::rptr::Status st;
    CHECK(om::rptr::parseStatusAnswer(plain, plain_len, &st));
    CHECK(st.valid);
    CHECK_EQ(st.battMv, 4112);
    CHECK_EQ(st.txQueue, 2);
    CHECK_EQ(st.noiseFloor, -117);
    CHECK_EQ(st.lastRssi, -83);
    CHECK_EQ(st.rxPackets, 123456u);
    CHECK_EQ(st.txPackets, 7890u);
    CHECK_EQ(st.airtimeSec, 3600u);
    CHECK_EQ(st.uptimeSec, 90061u);
    CHECK_EQ(st.sentFlood, 11u);
    CHECK_EQ(st.sentDirect, 22u);
    CHECK_EQ(st.recvFlood, 33u);
    CHECK_EQ(st.recvDirect, 44u);
    CHECK_EQ(st.errEvents, 5);
    CHECK_EQ(st.lastSnr4, 33);
    CHECK_EQ(st.directDups, 6);
    CHECK_EQ(st.floodDups, 7);
    CHECK_EQ(st.rxAirtimeSec, 7200u);
    CHECK_EQ(st.rxCrcErrors, 2u);
}

// S527 rA: where a RESPONSE goes when a ping is pending. The "sealed for" part is proved with the real
// openResponse: the oracle's status reply opens with the ping target's secret and parses as a status answer.
// That packet must be taken by the ping slot even when the session would also accept it. A packet sealed for
// the SESSION's target (a different source byte) is not a ping packet and goes to the session. A LOGIN answer
// sealed for the ping target is not a status answer, so it must still reach the session.
// S528 (Filip: "just leave it empty when no data"): an answered ping with no signal reading has NO Signal row;
// with a reading, the row is there and says "<n> dBm".
void testPingSheetSignalRow() {
    om::rptr::PingSheet p;
    p.answered  = true;
    p.uptimeSec = 3600;
    p.battMv    = 4100;
    p.haveRtt   = true;
    p.rttMs     = 900;
    om::ui::RxSheetLine out[om::ui::kRxSheetMaxRows];
    p.haveSignal = true;
    p.signalDbm  = 0;   // the vendor C6's unreadable RSSI
    int n = om::rptr::pingSheetLines(p, out, om::ui::kRxSheetMaxRows);
    bool has_signal = false;
    for (int i = 0; i < n; ++i) has_signal = has_signal || strcmp(out[i].label, "Signal") == 0;
    CHECK(!has_signal);
    p.signalDbm = -71;
    const int n2 = om::rptr::pingSheetLines(p, out, om::ui::kRxSheetMaxRows);
    CHECK(n2 == n + 1);
    has_signal = false;
    for (int i = 0; i < n2; ++i)
        if (strcmp(out[i].label, "Signal") == 0) has_signal = strcmp(out[i].value, "-71 dBm") == 0;
    CHECK(has_signal);
}

void testPingReplyRouting() {
    using om::rptr::PingReplyOwner;
    using om::rptr::routePingReply;

    uint8_t raw[256];
    const size_t n = fromHex(raw, sizeof(raw), kStatusReply);
    meshcore::View status;
    CHECK(meshcore::decode(raw, n, &status));
    uint8_t plain[256];
    size_t  plain_len = 0;
    const bool opens_ping = om::rptr::openResponse(g_self, g_a, g_secret, status, plain, sizeof(plain),
                                                   &plain_len);
    om::rptr::Status st;
    const bool is_status = opens_ping && om::rptr::parseStatusAnswer(plain, plain_len, &st);
    CHECK(opens_ping);
    CHECK(is_status);
    // Sealed for the ping target, and the session would take it too: the PING slot wins.
    CHECK(routePingReply(true, opens_ping, is_status, true) == PingReplyOwner::Ping);
    CHECK(routePingReply(true, opens_ping, is_status, true) != PingReplyOwner::Session);

    // A session status answer from ANOTHER key: the byte does not name the ping target, so the ping secret
    // cannot open it and the session takes it.
    uint8_t other[32] = {0};
    other[0] = 0x99;
    uint8_t other_secret[32] = {0};
    plain_len = 0;
    const bool opens_other = om::rptr::openResponse(g_self, other, other_secret, status, plain, sizeof(plain),
                                                    &plain_len);
    CHECK(!opens_other);
    CHECK(routePingReply(true, opens_other, false, true) == PingReplyOwner::Session);
    CHECK(routePingReply(true, opens_other, false, false) == PingReplyOwner::None);

    // A LOGIN answer sealed for the ping target's key is NOT a status answer: the session keeps it.
    uint8_t login_raw[128];
    const size_t ln = fromHex(login_raw, sizeof(login_raw), kLoginReply);
    meshcore::View login;
    CHECK(meshcore::decode(login_raw, ln, &login));
    plain_len = 0;
    const bool opens_login = om::rptr::openResponse(g_self, g_a, g_secret, login, plain, sizeof(plain),
                                                    &plain_len);
    om::rptr::Status not_status;
    const bool login_is_status = opens_login && om::rptr::parseStatusAnswer(plain, plain_len, &not_status);
    CHECK(opens_login);
    CHECK(!login_is_status);
    CHECK(routePingReply(true, opens_login, login_is_status, true) == PingReplyOwner::Session);
}

void testFoundList() {
    om::rptr::FoundList l;
    l.begin(0xAABBCCDDu, 1000);
    CHECK_EQ(l.count, 0);
    CHECK_EQ(l.answeredCount(), 0);
    CHECK(l.listening);
    CHECK(l.scanned);
    om::rptr::AddOutcome o = l.addAnswer(g_a, 32, "", false, true, 12, true, 4, 0, 1100);
    CHECK_EQ(o.at, 0);
    CHECK(!o.evicted);
    o = l.addAnswer(g_a, 32, "TEST-RPT", true, true, 16, true, 8, 1, 1200);   // same row
    CHECK_EQ(o.at, 0);
    CHECK_EQ(l.count, 1);
    CHECK_EQ(l.answeredCount(), 1);
    CHECK_STR(l.rows[0].name, "TEST-RPT");
    CHECK(l.rows[0].inContacts);
    CHECK(l.rows[0].scanAnswer);
    CHECK_EQ(l.rows[0].snrIn4, 16);
    CHECK_EQ(l.rows[0].signalDbm, 8);   // S525: our reading overwrote the earlier -? value in dBm
    CHECK_EQ(l.rows[0].hops, 1);
    // A prefix-only answer for a new key keeps only the bytes it carried. S529 M2: a NEWER answer is now
    // first (the display order is newest heard first), so it is at index 0, not after the older one.
    const uint8_t p2[6] = {9, 8, 7, 6, 5, 4};
    o = l.addAnswer(p2, 6, nullptr, false, false, 0, false, 0, 2, 1300);
    CHECK_EQ(o.at, 0);
    CHECK_EQ(l.rows[o.at].keyLen, 6);
    // The window closes exactly at kScanWindowMs.
    l.tick(1000 + om::rptr::kScanWindowMs - 1);
    CHECK(l.listening);
    l.tick(1000 + om::rptr::kScanWindowMs);
    CHECK(!l.listening);
    char text[32];
    l.stateText(text, sizeof(text));
    CHECK_STR(text, "2 found");
    // S526 rE: kMaxFound is 64. Fill the rest with current-scan answers; a NEW answer when EVERY row is an
    // answer is refused (there is no contact-only row to evict, and an answer never evicts another answer).
    for (int i = l.count; i < om::rptr::kMaxFound; i++) {
        uint8_t k[32] = {0};
        k[0] = (uint8_t)(100 + i);
        k[1] = 0xEE;
        (void)l.addAnswer(k, 32, nullptr, false, false, 0, false, 0, 0, 1400);
    }
    CHECK_EQ(l.count, om::rptr::kMaxFound);
    uint8_t extra[32] = {0};
    extra[0] = 0xFE;
    extra[1] = 0xED;
    o = l.addAnswer(extra, 32, nullptr, false, false, 0, false, 0, 0, 1500);
    CHECK_EQ(o.at, -1);
    CHECK(!o.evicted);
    CHECK_EQ(l.count, om::rptr::kMaxFound);
}

// S526 rE: the ONE order and the eviction rule. These checks are armed: with kMaxFound 16 the 20-contact
// late-answer case below leaves answeredCount() at 0 and indexOf(late) at -1.
void testFoundListOrder() {
    using om::rptr::AddOutcome;
    using om::rptr::FoundList;

    // (1) 20 contact repeaters, THEN the late scan answer: it must get a row (the v101 bug).
    {
        FoundList l;
        l.begin(0x12345678u, 1000);
        for (int i = 0; i < 20; i++) {
            uint8_t pub[32] = {0};
            pub[0] = (uint8_t)(0x40 + i);
            pub[1] = 0x0A;
            const AddOutcome c = l.upsertContact(pub, "contact", false, 1000u + (uint32_t)i, 1000);
            CHECK(c.at >= 0);
        }
        CHECK_EQ(l.count, 20);
        CHECK_EQ(l.answeredCount(), 0);
        uint8_t late[32] = {0};
        late[0] = 0xE0;
        late[1] = 0x8E;
        late[2] = 0xAD;
        const AddOutcome a = l.addAnswer(late, 32, "Argus", true, true, 8, true, -40, 0, 5000);
        CHECK(a.at >= 0);                     // fails on v101: addAnswer returned -1
        CHECK(l.indexOf(late) >= 0);          // and the row was not there
        CHECK_EQ(l.answeredCount(), 1);
        CHECK_EQ(l.rows[a.at].scanAnswer, true);
        // A scan answer is ahead of every contact, even the newest heard one.
        CHECK_EQ(a.at, 0);
    }

    // (2) S529 M2: inside the current scan the order is ARRIVAL, newest first (signal no longer decides it).
    {
        FoundList l;
        l.begin(1, 1000);
        uint8_t weak[32] = {0}, strong[32] = {0}, none[32] = {0};
        weak[0] = 0x10;
        strong[0] = 0x20;
        none[0] = 0x30;
        (void)l.addAnswer(weak, 32, "weak", true, false, 0, true, -80, 0, 1100);
        (void)l.addAnswer(strong, 32, "strong", true, false, 0, true, -40, 0, 1200);
        (void)l.addAnswer(none, 32, "none", true, false, 0, false, 0, 0, 1300);
        CHECK_EQ(l.indexOf(none), 0);     // arrived last
        CHECK_EQ(l.indexOf(strong), 1);
        CHECK_EQ(l.indexOf(weak), 2);     // arrived first
    }

    // (3) S529 M2: one display order by last heard (newest first); a favourite does NOT jump ahead.
    {
        FoundList l;
        l.begin(2, 1000);
        const uint32_t now_epoch = 1704067200u;   // 2024-01-01, the app's plausible clock floor
        l.setClock(now_epoch);
        uint8_t fav[32] = {0}, old[32] = {0}, recent[32] = {0};
        fav[0] = 0x51;
        old[0] = 0x52;
        recent[0] = 0x53;
        (void)l.upsertContact(old, "old", false, now_epoch - 7200u, 1000);
        (void)l.upsertContact(recent, "recent", false, now_epoch - 120u, 1000);
        (void)l.upsertContact(fav, "favourite", true, now_epoch - 10800u, 1000);
        CHECK(l.indexOf(recent) < l.indexOf(old));
        CHECK(l.indexOf(old) < l.indexOf(fav));   // 2 h ago before 3 h ago, favourite or not
    }

    // (4) the evicted row is the lowest-priority CONTACT-ONLY one (here: the oldest heard), never an answer.
    {
        FoundList l;
        l.begin(3, 1000);
        uint8_t oldest[32] = {0};
        for (int i = 0; i < om::rptr::kMaxFound; i++) {
            uint8_t pub[32] = {0};
            pub[0] = (uint8_t)(0x60 + i);
            pub[1] = 0x0B;
            if (i == 0) memcpy(oldest, pub, sizeof(oldest));
            const AddOutcome c = l.upsertContact(pub, "contact", false, 100u + (uint32_t)i, 1000);
            CHECK(c.at >= 0);
        }
        CHECK_EQ(l.count, om::rptr::kMaxFound);
        uint8_t answer[32] = {0};
        answer[0] = 0xAA;
        answer[1] = 0xBB;
        const AddOutcome a = l.addAnswer(answer, 32, "late", true, true, 4, true, -50, 0, 2000);
        CHECK(a.at >= 0);
        CHECK(a.evicted);
        CHECK(memcmp(a.evictedPrefix, oldest, 6) == 0);
        CHECK(l.indexOf(oldest) < 0);
        CHECK(l.indexOf(answer) >= 0);
        CHECK_EQ(l.count, om::rptr::kMaxFound);
        CHECK_EQ(l.answeredCount(), 1);
    }
}

// S529 M2 (armed): ONE display order by when we last heard the repeater, newest first. The four rows the
// ticket names must come out scan-now, contact-2m, favourite-3h, never-heard; the never row is last by name.
// The eviction order is SEPARATE: the favourite is the OLDEST row here, so the old "last row" victim would
// evict it; the 64-row rule must take a plain contact and keep the favourite.
void testFoundListHeardOrderS529() {
    using om::rptr::AddOutcome;
    using om::rptr::FoundList;
    const uint32_t now_epoch = 1704067200u;   // 2024-01-01, the clock floor the app calls plausible

    uint8_t scan[32] = {0}, recent[32] = {0}, fav[32] = {0}, never[32] = {0};
    scan[0]   = 0x11;
    recent[0] = 0x22;
    fav[0]    = 0x33;
    never[0]  = 0x44;

    FoundList l;
    l.begin(77, 1000);
    l.setClock(now_epoch);
    (void)l.upsertContact(never, "aaa-never", false, 0, 1000);                          // never heard
    (void)l.upsertContact(fav, "bbb-favourite", true, now_epoch - 3u * 3600u, 1000);   // 3 h ago
    (void)l.upsertContact(recent, "ccc-two-min", false, now_epoch - 2u * 60u, 1000);    // 2 min ago
    (void)l.addAnswer(scan, 32, "ddd-scan", true, false, 0, true, -50, 0, 1000);        // now (arrival)
    CHECK_EQ(l.indexOf(scan), 0);
    CHECK_EQ(l.indexOf(recent), 1);
    CHECK_EQ(l.indexOf(fav), 2);      // favourite no longer jumps the display order
    CHECK_EQ(l.indexOf(never), 3);    // never heard is last, then by name
    CHECK_EQ(l.answeredCount(), 1);

    // The rows show the SAME ages the order used, through the app's formatter; an unset clock cannot turn a
    // contact's epoch heardAt into a false "just now".
    char ago[20];
    om::rptr::heardAgoText(l.rows[l.indexOf(scan)], now_epoch, 1000, ago, sizeof(ago));
    CHECK_STR(ago, "just now");
    om::rptr::heardAgoText(l.rows[l.indexOf(recent)], now_epoch, 1000, ago, sizeof(ago));
    CHECK_STR(ago, "2m ago");
    om::rptr::heardAgoText(l.rows[l.indexOf(fav)], now_epoch, 1000, ago, sizeof(ago));
    CHECK_STR(ago, "3h ago");
    om::rptr::heardAgoText(l.rows[l.indexOf(never)], now_epoch, 1000, ago, sizeof(ago));
    CHECK_STR(ago, "never");
    om::rptr::heardAgoText(l.rows[l.indexOf(recent)], 0, 1000, ago, sizeof(ago));
    CHECK_STR(ago, "never");   // unset clock: the safe rule, not a 1970 subtraction

    // Eviction: fill the 64 rows with the favourite OLDEST of all, then a scan answer arrives. The old
    // display-last victim would be the favourite; the separate eviction order must take a plain contact.
    FoundList f;
    f.begin(78, 2000);
    f.setClock(now_epoch);
    uint8_t favourite[32] = {0}, oldest_plain[32] = {0};
    favourite[0] = 0x55;
    (void)f.upsertContact(favourite, "favourite", true, now_epoch - 100000u, 2000);   // the oldest row
    for (int i = 0; i < om::rptr::kMaxFound - 1; ++i) {
        uint8_t pub[32] = {0};
        pub[0] = (uint8_t)(0x60 + i);
        pub[1] = 0x99;
        if (i == 0) memcpy(oldest_plain, pub, sizeof(oldest_plain));
        (void)f.upsertContact(pub, "plain", false, now_epoch - 5000u + (uint32_t)i, 2000);
    }
    CHECK_EQ(f.count, om::rptr::kMaxFound);
    CHECK_EQ(f.indexOf(favourite), f.count - 1);   // the DISPLAY puts the oldest favourite last...
    uint8_t answer[32] = {0};
    answer[0] = 0xAA;
    answer[1] = 0xBB;
    const AddOutcome a = f.addAnswer(answer, 32, "new", true, false, 0, true, -40, 0, 2100);
    CHECK(a.at >= 0);
    CHECK(a.evicted);
    CHECK(memcmp(a.evictedPrefix, oldest_plain, 6) == 0);   // ...but EVICTION takes the oldest plain contact
    CHECK(f.indexOf(favourite) >= 0);                       // the favourite is protected
    CHECK(f.indexOf(oldest_plain) < 0);
    CHECK(f.indexOf(answer) >= 0);
}

// S526 rG (1a-1d): contacts compete for the 64 rows. Armed: v105 kept the first 64 contacts in table order,
// so the three favourites at the END, the recently-heard newcomer and the single refusal line all fail there.
void testFoundListPriority() {
    using om::rptr::AddOutcome;
    using om::rptr::FoundList;

    // (1) 82 contacts with THREE favourites at the END: all three must be listed.
    {
        FoundList l;
        l.begin(0xC0FFEEu, 1000);
        for (int i = 0; i < 82; i++) {
            uint8_t pub[32] = {0};
            pub[0] = (uint8_t)(0x20 + i);
            pub[1] = 0x7A;
            const bool fav = i >= 79;
            const AddOutcome c = l.upsertContact(pub, "c", fav, 1000u + (uint32_t)i, 1000);
            if (i >= 79) CHECK(c.at >= 0);
        }
        CHECK_EQ(l.count, om::rptr::kMaxFound);
        for (int i = 79; i < 82; i++) {
            uint8_t pub[32] = {0};
            pub[0] = (uint8_t)(0x20 + i);
            pub[1] = 0x7A;
            CHECK(l.indexOf(pub) >= 0);
            CHECK(l.rows[l.indexOf(pub)].favourite);
        }
        CHECK_EQ(l.totalRepeaters(82), 82);
        char text[64];
        om::rptr::headerText(text, sizeof(text), l.count, l.totalRepeaters(82), false, 0);
        CHECK_STR(text, "64 of 82 repeaters");
        om::rptr::headerText(text, sizeof(text), l.count, l.totalRepeaters(82), true, 2);
        CHECK_STR(text, "64 of 82 repeaters \xC2\xB7 2 answered");
    }

    // (2) a recently-heard contact beats an older one for the LAST row.
    {
        FoundList l;
        l.begin(1, 1000);
        uint8_t oldest[32] = {0};
        for (int i = 0; i < om::rptr::kMaxFound; i++) {
            uint8_t pub[32] = {0};
            pub[0] = (uint8_t)(0x40 + i);
            pub[1] = 0x33;
            if (i == 0) memcpy(oldest, pub, sizeof(oldest));
            (void)l.upsertContact(pub, "old", false, 100u + (uint32_t)i, 1000);
        }
        uint8_t recent[32] = {0};
        recent[0] = 0xD1;
        recent[1] = 0x44;
        const AddOutcome c = l.upsertContact(recent, "recent", false, 9999, 1000);
        CHECK(c.at >= 0);
        CHECK(c.evicted);
        CHECK(l.indexOf(recent) >= 0);
        CHECK(l.indexOf(oldest) < 0);
    }

    // (3) a scan answer is NEVER evicted by a contact.
    {
        FoundList l;
        l.begin(2, 1000);
        uint8_t answers[10][32] = {};
        for (int i = 0; i < 10; i++) {
            answers[i][0] = (uint8_t)(0x80 + i);
            answers[i][1] = 0x55;
            (void)l.addAnswer(answers[i], 32, "", false, false, 0, false, 0, 0, 1100);
        }
        for (int i = 0; i < om::rptr::kMaxFound - 10; i++) {
            uint8_t pub[32] = {0};
            pub[0] = (uint8_t)(0x10 + i);
            pub[1] = 0x66;
            (void)l.upsertContact(pub, "contact", false, 100u + (uint32_t)i, 1000);
        }
        CHECK_EQ(l.count, om::rptr::kMaxFound);
        CHECK_EQ(l.answeredCount(), 10);
        uint8_t contact[32] = {0};
        contact[0] = 0x01;
        contact[1] = 0x02;
        const AddOutcome c = l.upsertContact(contact, "late contact", true, 99999, 1200);
        CHECK(c.at >= 0);                 // a HIGHER-priority contact takes a contact-only row...
        CHECK_EQ(l.count, om::rptr::kMaxFound);
        CHECK_EQ(l.answeredCount(), 10);  // ...and every answer is still there: v105 refused this contact.
        for (int i = 0; i < 10; i++) CHECK(l.indexOf(answers[i]) >= 0);
    }

    // (4) the refusal-log helper: "log" ONCE per key, "quiet" after; begin() clears the ledger.
    {
        FoundList l;
        l.begin(3, 1000);
        uint8_t k1[6] = {1, 2, 3, 4, 5, 6};
        uint8_t k2[6] = {9, 8, 7, 6, 5, 4};
        CHECK(l.refusalShouldLog(k1));
        CHECK(!l.refusalShouldLog(k1));
        CHECK(l.refusalShouldLog(k2));
        CHECK(!l.refusalShouldLog(k2));
        l.begin(4, 2000);
        CHECK(l.refusalShouldLog(k1));   // a rebuilt list may speak again
    }

    // (5) the header's unchanged form when every repeater fits.
    {
        char text[64];
        om::rptr::headerText(text, sizeof(text), 20, 20, false, 0);
        CHECK_STR(text, "20 repeaters");
        om::rptr::headerText(text, sizeof(text), 20, 20, true, 0);
        CHECK_STR(text, "20 repeaters \xC2\xB7 0 answered");
    }
}

void testPassword() {
    char out[32];
    CHECK_EQ(om::rptr::passwordFilter("ab\tcd\x7f!", out, sizeof(out)), 5);
    CHECK_STR(out, "abcd!");
    CHECK_EQ(om::rptr::passwordFilter("0123456789abcdefgh", out, sizeof(out)), 15);
    CHECK_STR(out, "0123456789abcde");
}

// S526 rE: SETTINGS › Admin password. CommonCLI.cpp:267-272 echoes the new password in its reply
// ("password now: <pw>"), so this pins the ONE success test and the masked text the shell/log uses.
void testPasswordCommand() {
    const char* pw = "S3cret phrase";
    char        line[64];
    CHECK_EQ(om::rptr::cliPassword(line, sizeof(line), pw), (int)strlen("password S3cret phrase"));
    CHECK_STR(line, "password S3cret phrase");
    CHECK(om::rptr::cliLineIsPassword(line));
    CHECK(!om::rptr::cliLineIsPassword("get name"));
    CHECK(!om::rptr::cliLineIsPassword("passwordx 1"));
    // Empty, spaces-only, 16 characters and non-printable are refused before a sheet is raised.
    CHECK_EQ(om::rptr::cliPassword(line, sizeof(line), ""), 0);
    CHECK_STR(line, "");
    CHECK_EQ(om::rptr::cliPassword(line, sizeof(line), "     "), 0);
    CHECK_EQ(om::rptr::cliPassword(line, sizeof(line), "0123456789abcdef"), 0);   // 16 > 15
    CHECK(om::rptr::cliPassword(line, sizeof(line), "0123456789abcde") > 0);      // 15 is legal
    CHECK_EQ(om::rptr::cliPassword(line, sizeof(line), "ab\tcd"), 0);

    // Success is the reply's PREFIX only. A reply that merely starts with "password" is not a success.
    CHECK(om::rptr::passwordAnswerOk("password now: S3cret phrase"));
    CHECK(!om::rptr::passwordAnswerOk("password now"));
    CHECK(!om::rptr::passwordAnswerOk("Error, bad chars"));
    CHECK(!om::rptr::passwordAnswerOk(nullptr));
    CHECK_STR(om::rptr::passwordAnswerText(true), "password changed");
    CHECK_STR(om::rptr::passwordAnswerText(false), "password not changed");

    // The line's log text is exactly "password <hidden>", and neither it nor the answer text may contain ANY
    // four-character piece of the sample password.
    CHECK(om::rptr::cliPassword(line, sizeof(line), pw) > 0);   // the refusal checks above emptied it
    char masked[64];
    CHECK(om::rptr::cliLogText(masked, sizeof(masked), line) > 0);
    CHECK_STR(masked, "password <hidden>");
    CHECK(om::rptr::cliLogText(masked, sizeof(masked), "get name") > 0);
    CHECK_STR(masked, "get name");
    const char* answer_text = om::rptr::passwordAnswerText(om::rptr::passwordAnswerOk("password now: S3cret phrase"));
    CHECK_STR(answer_text, "password changed");
    for (size_t i = 0; i + 4 <= strlen(pw); i++) {
        char chunk[5] = {pw[i], pw[i + 1], pw[i + 2], pw[i + 3], '\0'};
        CHECK(strstr(om::rptr::passwordAnswerText(true), chunk) == nullptr);
        char logtext[64];
        CHECK(om::rptr::cliLogText(logtext, sizeof(logtext), line) > 0);
        CHECK(strstr(logtext, chunk) == nullptr);
        CHECK(strstr(answer_text, chunk) == nullptr);
    }

    // S526 v104 (Claude): the rc-collector fork wants `password <old> <new>` over the air and says so in a reply
    // that carries no password (its CommonCLI.cpp:336); the two-arg line is masked exactly like the one-arg line.
    CHECK(om::rptr::passwordAnswerWantsOld("Error: usage: password <old> <new>"));
    CHECK(!om::rptr::passwordAnswerWantsOld("Error: wrong password"));
    CHECK(!om::rptr::passwordAnswerWantsOld("password now: x"));
    CHECK(!om::rptr::passwordAnswerWantsOld(nullptr));
    char two[64];
    CHECK_EQ(om::rptr::cliPasswordTwoArg(two, sizeof(two), "oldpw", "newpw"), (int)strlen("password oldpw newpw"));
    CHECK_STR(two, "password oldpw newpw");
    CHECK_EQ(om::rptr::cliPasswordTwoArg(two, sizeof(two), "old pw", "newpw"), 0);   // the fork splits at a space
    CHECK_EQ(om::rptr::cliPasswordTwoArg(two, sizeof(two), "", "newpw"), 0);
    CHECK_EQ(om::rptr::cliPasswordTwoArg(two, sizeof(two), "oldpw", ""), 0);
    CHECK_EQ(om::rptr::cliPasswordTwoArg(two, 10, "oldpw", "newpw"), 0);   // too long for the buffer: refused, wiped
    CHECK_STR(two, "");
    CHECK(om::rptr::cliPasswordTwoArg(two, sizeof(two), "oldpw", pw) > 0);
    CHECK(om::rptr::cliLogText(masked, sizeof(masked), two) > 0);
    CHECK_STR(masked, "password <hidden>");
    CHECK_STR(om::rptr::passwordAnswerText(false, "Error: wrong password"),
              "password not changed: the repeater refused the old password");
    CHECK_STR(om::rptr::passwordAnswerText(false, "password now: leak"), "password not changed");
    CHECK_STR(om::rptr::passwordAnswerText(true, "password now: leak"), "password changed");

    // The row's value is bullets, then the notice; never a value that was read back.
    om::rptr::Settings st;
    char                v[64];
    CHECK(om::rptr::settingsRowValue(st, (int)om::rptr::SetRow::AdminPassword, v, sizeof(v)));
    CHECK_STR(v, "\xe2\x80\xa2\xe2\x80\xa2\xe2\x80\xa2\xe2\x80\xa2");
    st.passwordChanged = true;
    CHECK(om::rptr::settingsRowValue(st, (int)om::rptr::SetRow::AdminPassword, v, sizeof(v)));
    CHECK_STR(v, "password changed");
    CHECK_STR(om::rptr::setRowLabel((int)om::rptr::SetRow::AdminPassword), "Admin password");
    CHECK(om::rptr::setRowIsPassword((int)om::rptr::SetRow::AdminPassword));
    CHECK(!om::rptr::setRowIsText((int)om::rptr::SetRow::AdminPassword));
    CHECK(!om::rptr::setRowIsAction((int)om::rptr::SetRow::AdminPassword));
    CHECK(om::rptr::setRowReadCmd((int)om::rptr::SetRow::AdminPassword) == nullptr);
    CHECK(om::rptr::setRowActionCmd((int)om::rptr::SetRow::AdminPassword) == nullptr);
    CHECK_EQ((int)om::rptr::SetRow::AdminPassword + 1, (int)om::rptr::SetRow::Reboot);   // before Reboot
}

void testLoginMachine() {
    om::rptr::LoginMachine m;
    m.begin(5000, 3000);
    CHECK(m.busy());
    CHECK_EQ(m.deadlineMs, 5000u + 3000u + om::rptr::kLoginExtraMs);
    CHECK(!m.tick(m.deadlineMs - 1));
    CHECK(m.tick(m.deadlineMs));
    CHECK(m.state == om::rptr::LoginState::NoAnswer);
    CHECK(!m.tick(m.deadlineMs + 100));
    om::rptr::LoginAnswer a;
    a.ok = true;
    a.admin = true;
    m.begin(100, 0);
    m.succeed(a, 350);
    CHECK(m.state == om::rptr::LoginState::Admin);
    CHECK_EQ(m.rttMs, 250);
    CHECK(m.loggedIn());
    m.reset();
    CHECK(m.state == om::rptr::LoginState::Idle);
    // A refused answer: a reply that arrived but was not a login.
    om::rptr::LoginAnswer no;
    m.begin(0, 10);
    m.succeed(no, 20);
    CHECK(m.state == om::rptr::LoginState::Refused);
    CHECK_EQ(om::rptr::requestDeadlineMs(700, 2500, 8000), 8000u);
    CHECK_EQ(om::rptr::requestDeadlineMs(7000, 2500, 8000), 9500u);
}

void testFormatting() {
    char b[32];
    om::rptr::uptimeText(b, sizeof(b), 90061);
    CHECK_STR(b, "1d 01:01");
    om::rptr::uptimeText(b, sizeof(b), 4 * 3600 + 2 * 60);
    CHECK_STR(b, "4h 02m");
    om::rptr::uptimeText(b, sizeof(b), 12 * 60 + 30);
    CHECK_STR(b, "12m 30s");
    om::rptr::batteryVoltsText(b, sizeof(b), 4112);
    CHECK_STR(b, "4.11 V");
    om::rptr::batteryVoltsText(b, sizeof(b), 0);
    CHECK_STR(b, "n/a");
    CHECK_EQ(om::rptr::batteryPercent(4112), 92);
    CHECK_EQ(om::rptr::batteryPercent(0), -1);
    om::rptr::snrText(b, sizeof(b), 33);
    CHECK_STR(b, "8.25 dB");
    om::rptr::snrText(b, sizeof(b), -7);
    CHECK_STR(b, "-1.75 dB");
}

// ------------------------------------------------------- EST-470: the CLI path, against the SAME oracle
// Both frames and answers below are the oracle's output (PyNaCl/libsodium X25519 + cryptography AES-128-ECB +
// hmac/hashlib), built from the layouts in rptr_wire.h - never from this port. Run 2026-11-19 for the ticket:
//
//   cli flood  "set tx 20"   ts 1750000000 -> header 0x09, path_len 0x40, A.pub[0] 03.pub[0] seal(...)
//   cli direct "set tx 20"   the same with header 0x0a, path_len 0x41, path ab cd
//   answer     ts|0x04|text  header 0x09, path_len 0x40, OUR pub[0] then A.pub[0]
const char* kCliSetTx = "0940290338839611b685d258dc60576dfc796605357f";
const char* kCliSetTxDirect = "0a41abcd290338839611b685d258dc60576dfc796605357f";
const char* kCliClockSync = "09402903a351995eb891fdb374e43ebf11865a9fa8a6";
const char* kCliGetName = "09402903bf808de9101139a6d8f71d0346e23aa5b662";
const char* kAnsOk = "09400329615ebb633ed362d194685ff4be6b0790832c";
const char* kAnsName = "09400329ed9f392f77fab77b79d82e609ede29df7c3b61a9cb219b7ac620fc24afd38d1b8ef3";
const char* kAnsTx = "09400329b1680c0a7418692f8350862c824eb2575881";
const char* kAnsOn = "094003291c45d5f74d267951353aab36c8b2ab0f52be36849e1fa575e02073877097c3692687";
const char* kAnsErrClock = "094003294ad5016f6ab374dfc3088eb25e38641c2ca9869ab4adb700606adcb0f65014ef6d192f0b76db4ff0c6eccf2bf28627efd696";
const char* kAnsLat = "094003291157f214043495b323957a1fc5ca380d1cfb";
const char* kAnsLon = "094003298e75ffb7a124b3b87b78edd31d93685c90de";
const char* kAnsRepeat = "09400329f8f9413f524fe619c7dda3c22ea52336b2ca";
const char* kAnsOwner = "09400329af8c67763d8ff2d36f2341af3cfc80791b44b4d7b1aa02667c0deae34af76081ecbd";
const char* kAnsAdvertLocal = "094003294fa212d2ef6817d98ed49b0ff93be8c00cc95ef677ec6a2800ce81937635c7bc9f4a";
const char* kAnsAdvertFlood = "0940032912b57a706f75288782ac03c88615e39819021dd5576b9ed389ee0b62f53b2e39d253";
// ts|0x00|"hello": a PLAIN text from the SAME repeater. It must reach the DM code, never the CLI queue.
const char* kAnsPlain = "09400329441f5c30ec73ec1209eed5ac42f12ded7a96";

// One answer frame -> the value its row should hold, through openCliAnswer + parseCliReply + settingsApplyRead.
bool readAnswer(const char* hex, const char* read_cmd, om::rptr::Settings* s) {
    uint8_t raw[256];
    const size_t n = fromHex(raw, sizeof(raw), hex);
    if (n == 0) return false;
    meshcore::View v;
    if (!meshcore::decode(raw, n, &v)) return false;
    uint8_t plain[256];
    size_t plain_len = 0;
    if (!om::rptr::openCliAnswer(g_self, g_a, g_secret, v, plain, sizeof(plain), &plain_len)) return false;
    om::rptr::CliReply r;
    if (!om::rptr::parseCliReply(plain, plain_len, &r)) return false;
    return om::rptr::settingsApplyRead(s, read_cmd, r.text);
}

void testCliFrames() {
    const uint8_t path_bad[2] = {0x01, 0x02};
    uint8_t frame[192];
    size_t n = om::rptr::buildCli(g_self, g_a, g_secret, 1750000000u, "set tx 20", nullptr, 0, frame,
                                  sizeof(frame));
    CHECK_EQ(n, 22);
    CHECK(frameEquals(frame, n, kCliSetTx));
    // The SAME line down the route learned at login: DIRECT, one 1-byte hop (0x41), path copied verbatim.
    // A path_len that is not a legal route (hash size 4 is reserved, Packet.cpp:13-18) is refused by the
    // DIRECT branch itself: no partial frame, nothing queued.
    CHECK_EQ(om::rptr::buildCli(g_self, g_a, g_secret, 1750000000u, "set tx 20", path_bad, 0xC0, frame,
                                sizeof(frame)), 0);
    const uint8_t path[2] = {0xAB, 0xCD};
    n = om::rptr::buildCli(g_self, g_a, g_secret, 1750000000u, "set tx 20", path, 0x41, frame, sizeof(frame));
    CHECK(frameEquals(frame, n, kCliSetTxDirect));

    n = om::rptr::buildCli(g_self, g_a, g_secret, 1750000010u, "clock sync", nullptr, 0, frame, sizeof(frame));
    CHECK(frameEquals(frame, n, kCliClockSync));
    n = om::rptr::buildCli(g_self, g_a, g_secret, 1750000020u, "get name", nullptr, 0, frame, sizeof(frame));
    CHECK(frameEquals(frame, n, kCliGetName));

    // What never goes on the air: an empty line, and a line longer than MeshCore's MAX_TEXT_LEN.
    CHECK_EQ(om::rptr::buildCli(g_self, g_a, g_secret, 1, "", nullptr, 0, frame, sizeof(frame)), 0);
    char longline[200];
    memset(longline, 'x', sizeof(longline));
    longline[sizeof(longline) - 1] = '\0';
    CHECK_EQ(om::rptr::buildCli(g_self, g_a, g_secret, 1, longline, nullptr, 0, frame, sizeof(frame)), 0);
    // A buffer one byte short leaves nothing behind: no partial frame is ever queued.
    CHECK_EQ(om::rptr::buildCli(g_self, g_a, g_secret, 1, "set tx 20", nullptr, 0, frame, 21), 0);
}

// The answer is a NORMAL TXT_MSG: the DM codec opens it too (which is exactly why it would otherwise land in a
// DM thread), and only the CLI type check takes it to RPTR instead.
void testCliAnswerIsATxtMsg() {
    uint8_t raw[256];
    const size_t n = fromHex(raw, sizeof(raw), kAnsTx);
    meshcore::View v;
    CHECK(meshcore::decode(raw, n, &v));
    meshcore::DmMessage dm;
    CHECK(meshcore::dmOpen(g_self, v, g_a, 1, 0, &dm));
    CHECK_EQ(dm.txt_type, om::rptr::kTxtTypeCliData);
    CHECK_STR(dm.text, "> 20");
    CHECK_EQ(dm.timestamp, 1750000023u);

    // The ROUTING rule mc_link.cpp implements, in the same order: RPTR first, the DM code only if that refuses.
    enum class Where { Rptr, Dm, Dropped };
    auto route = [&](const char* hex) {
        uint8_t buf[256];
        const size_t len = fromHex(buf, sizeof(buf), hex);
        meshcore::View p;
        if (!meshcore::decode(buf, len, &p)) return Where::Dropped;
        uint8_t plain[256];
        size_t plain_len = 0;
        if (om::rptr::openCliAnswer(g_self, g_a, g_secret, p, plain, sizeof(plain), &plain_len)) {
            om::rptr::CliReply r;
            if (om::rptr::parseCliReply(plain, plain_len, &r)) return Where::Rptr;
        }
        meshcore::DmMessage m;
        if (meshcore::dmOpen(g_self, p, g_a, 1, 0, &m)) return Where::Dm;
        return Where::Dropped;
    };
    CHECK(route(kAnsTx) == Where::Rptr);              // a CLI answer from the login target: RPTR, never a DM
    CHECK(route(kAnsOk) == Where::Rptr);
    CHECK(route(kAnsPlain) == Where::Dm);             // a PLAIN text from that same node still reaches Chat
    CHECK(route(kCliSetTx) == Where::Dropped);        // our own CLI frame is addressed to the repeater, not to us

    // A frame addressed to somebody else, or sourced by somebody else, is not ours.
    uint8_t other[256];
    memcpy(other, raw, n);
    other[2] ^= 0xFF;                                  // dest hash: no longer our pub_key[0]
    meshcore::View w;
    CHECK(meshcore::decode(other, n, &w));
    uint8_t plain[256];
    size_t plain_len = 0;
    CHECK(!om::rptr::openCliAnswer(g_self, g_a, g_secret, w, plain, sizeof(plain), &plain_len));
    memcpy(other, raw, n);
    other[3] ^= 0xFF;                                  // src hash: no longer the login target's
    CHECK(meshcore::decode(other, n, &w));
    CHECK(!om::rptr::openCliAnswer(g_self, g_a, g_secret, w, plain, sizeof(plain), &plain_len));
    // The wrong secret never opens it (a different repeater with the same first byte cannot answer for this one).
    uint8_t wrong[32] = {0};
    CHECK(meshcore::decode(raw, n, &w));
    CHECK(!om::rptr::openCliAnswer(g_self, g_a, wrong, w, plain, sizeof(plain), &plain_len));
}

void testCliAnswersPerCommand() {
    om::rptr::Settings s;
    // The read ladder, in the order the link sends it: one value per row, Position taking two lines.
    // S529 round L: the first SIX are the login's lines (name, lat, lon, repeat, tx, radio); Owner info and
    // Power save follow, which is exactly why they now show "r reads" after a login.
    CHECK_STR(om::rptr::setReadCmd(0), om::rptr::kCliGetName);
    CHECK_STR(om::rptr::setReadCmd(1), om::rptr::kCliGetLat);
    CHECK_STR(om::rptr::setReadCmd(2), om::rptr::kCliGetLon);
    CHECK_STR(om::rptr::setReadCmd(3), om::rptr::kCliGetRepeat);
    CHECK_STR(om::rptr::setReadCmd(4), om::rptr::kCliGetTx);
    CHECK_STR(om::rptr::setReadCmd(5), om::rptr::kCliGetRadio);
    CHECK_STR(om::rptr::setReadCmd(6), om::rptr::kCliGetOwner);
    CHECK_STR(om::rptr::setReadCmd(7), om::rptr::kCliPowerSavingRead);
    CHECK_STR(om::rptr::setReadCmd(8), om::rptr::kCliGetRxDelay);
    CHECK_STR(om::rptr::setReadCmd(9), om::rptr::kCliGetTxDelay);
    CHECK_STR(om::rptr::setReadCmd(10), om::rptr::kCliGetDirectTxDelay);
    CHECK_STR(om::rptr::setReadCmd(11), om::rptr::kCliGetAf);
    CHECK_STR(om::rptr::setReadCmd(12), om::rptr::kCliGetFloodMax);
    CHECK_STR(om::rptr::setReadCmd(13), om::rptr::kCliGetLoopDetect);
    CHECK_STR(om::rptr::setReadCmd(14), om::rptr::kCliGetMultiAcks);
    CHECK_STR(om::rptr::setReadCmd(15), om::rptr::kCliGetAdvertInterval);
    CHECK_STR(om::rptr::setReadCmd(16), om::rptr::kCliGetFloodAdvertInterval);
    CHECK_STR(om::rptr::setReadCmd(17), om::rptr::kCliGetPathHash);
    CHECK_STR(om::rptr::setReadCmd(18), om::rptr::kCliGetIntThresh);
    CHECK_STR(om::rptr::setReadCmd(19), om::rptr::kCliGetAgcReset);
    CHECK_STR(om::rptr::setReadCmd(20), om::rptr::kCliGetCad);
    CHECK_STR(om::rptr::setReadCmd(21), om::rptr::kCliGetRxGain);
    CHECK_STR(om::rptr::setReadCmd(22), om::rptr::kCliGetDutycycle);
    CHECK(om::rptr::setReadCmd(23) == nullptr);
    CHECK_EQ(om::rptr::kSetReadCount, 23);
    CHECK_EQ(om::rptr::setReadRow(om::rptr::kCliGetRadio), (int)om::rptr::SetRow::RadioFreq);
    CHECK_EQ(om::rptr::setReadRow(om::rptr::kCliGetDutycycle), (int)om::rptr::SetRow::Dutycycle);
    CHECK_EQ(om::rptr::setReadRow(om::rptr::kCliGetLon), (int)om::rptr::SetRow::Position);
    CHECK_EQ(om::rptr::setReadRow("how are you"), -1);
    // S529 round L: a login reads exactly six lines (name, lat, lon, repeat, tx, radio). Everything after
    // them - Owner, Power save and the 2b rows - is read on demand by `r`/`a`.
    CHECK_EQ(om::rptr::kSetReadLoginCount, 6);
    CHECK_STR(om::rptr::setReadCmd(om::rptr::kSetReadLoginCount - 1), om::rptr::kCliGetRadio);
    CHECK(!om::rptr::setRowReadOnDemand((int)om::rptr::SetRow::Name));
    CHECK(!om::rptr::setRowReadOnDemand((int)om::rptr::SetRow::RadioFreq));
    CHECK(om::rptr::setRowReadOnDemand((int)om::rptr::SetRow::Owner));
    CHECK(om::rptr::setRowReadOnDemand((int)om::rptr::SetRow::PowerSave));
    CHECK(om::rptr::setRowReadOnDemand((int)om::rptr::SetRow::RxDelay));
    CHECK(om::rptr::setRowReadOnDemand((int)om::rptr::SetRow::Dutycycle));

    // Nothing read yet: every row says so instead of guessing.
    char v[64];
    for (int row = 0; row < (int)om::rptr::SetRow::TxPower + 1; row++)
        CHECK(!om::rptr::settingsRowValue(s, row, v, sizeof(v)));

    // Name. `get name` answers "> <name>" (CommonCLI.cpp:715-717).
    CHECK(readAnswer(kAnsName, om::rptr::kCliGetName, &s));
    CHECK(s.nameOk);
    CHECK_STR(s.name, "RPT-Test-A");
    CHECK(om::rptr::settingsRowValue(s, (int)om::rptr::SetRow::Name, v, sizeof(v)));
    CHECK_STR(v, "RPT-Test-A");

    // Owner info, with the repeater's '|' for the newline it stores (CommonCLI.cpp:733-745).
    CHECK(readAnswer(kAnsOwner, om::rptr::kCliGetOwner, &s));
    CHECK_STR(s.owner, "ops|TestBox");

    // Position: two answers, each landing on its own half.
    CHECK(readAnswer(kAnsLat, om::rptr::kCliGetLat, &s));
    CHECK(s.latOk);
    CHECK(!s.positionOk());
    CHECK(!om::rptr::settingsRowValue(s, (int)om::rptr::SetRow::Position, v, sizeof(v)));
    CHECK(readAnswer(kAnsLon, om::rptr::kCliGetLon, &s));
    CHECK(s.positionOk());
    CHECK_EQ(s.latE6, 46250000);
    CHECK_EQ(s.lonE6, 14500000);
    CHECK(om::rptr::settingsRowValue(s, (int)om::rptr::SetRow::Position, v, sizeof(v)));
    CHECK_STR(v, "46.25000, 14.50000");

    // Repeat, and Power save (whose answer is a bare "on - After 2 minutes" on the ESP32, CommonCLI.cpp:439-451).
    CHECK(readAnswer(kAnsRepeat, om::rptr::kCliGetRepeat, &s));
    CHECK(s.repeatOk);
    CHECK(!s.repeat);
    CHECK(readAnswer(kAnsOn, om::rptr::kCliPowerSavingRead, &s));
    CHECK(s.psOk);
    CHECK(s.powerSave);
    CHECK(om::rptr::settingsRowValue(s, (int)om::rptr::SetRow::PowerSave, v, sizeof(v)));
    CHECK_STR(v, "on");

    // TX power: "> 20" (CommonRadioPrefs.cpp:137-139).
    CHECK(readAnswer(kAnsTx, om::rptr::kCliGetTx, &s));
    CHECK_EQ(s.tx, 20);
    CHECK(om::rptr::settingsRowValue(s, (int)om::rptr::SetRow::TxPower, v, sizeof(v)));
    CHECK_STR(v, "20 dBm");

    // An answer to the WRONG line never becomes a value: "> 20" is not a coordinate and not an on/off.
    CHECK(!om::rptr::settingsApplyRead(&s, om::rptr::kCliGetLat, "> 200"));   // beyond 90 degrees
    CHECK(!om::rptr::settingsApplyRead(&s, om::rptr::kCliGetRepeat, "> 20"));
    // An error line and an unknown config are not values either, and leave the row as it was.
    CHECK(!om::rptr::settingsApplyRead(&s, om::rptr::kCliGetName, "Error, bad chars"));
    CHECK(!om::rptr::settingsApplyRead(&s, om::rptr::kCliGetTx, "??: tx"));
    CHECK_STR(s.name, "RPT-Test-A");
    CHECK_EQ(s.tx, 20);
    // reset(): a fresh login starts from nothing read.
    s.reset();
    CHECK(!om::rptr::settingsRowValue(s, (int)om::rptr::SetRow::Name, v, sizeof(v)));
}

// The action rows: their answer is a NOTICE, never a value. These three frames are the oracle's.
bool answerText(const char* hex, char* out, size_t cap) {
    uint8_t raw[256];
    const size_t n = fromHex(raw, sizeof(raw), hex);
    if (n == 0) return false;
    meshcore::View v;
    if (!meshcore::decode(raw, n, &v)) return false;
    uint8_t plain[256];
    size_t plain_len = 0;
    if (!om::rptr::openCliAnswer(g_self, g_a, g_secret, v, plain, sizeof(plain), &plain_len)) return false;
    om::rptr::CliReply r;
    if (!om::rptr::parseCliReply(plain, plain_len, &r)) return false;
    snprintf(out, cap, "%s", r.text);
    return true;
}

void testCliActionAnswers() {
    char text[192];
    CHECK(answerText(kAnsAdvertLocal, text, sizeof(text)));
    CHECK_STR(text, "OK - zerohop advert sent");
    CHECK(om::rptr::cliAnswerKind(text) == om::rptr::CliAnswer::Ok);
    CHECK(answerText(kAnsAdvertFlood, text, sizeof(text)));
    CHECK_STR(text, "OK - Advert sent");
    CHECK(om::rptr::cliAnswerKind(text) == om::rptr::CliAnswer::Ok);
    // `clock sync` is refused when our clock is behind the repeater's: the page must show THAT, not "OK".
    CHECK(answerText(kAnsErrClock, text, sizeof(text)));
    CHECK_STR(text, "ERR: clock cannot go backwards");
    CHECK(om::rptr::cliAnswerKind(text) == om::rptr::CliAnswer::Error);
    // S526 rG (3): ONLY the `clock sync` line maps that exact answer to the calm note; another line keeps
    // the Error verdict, which is what the page's red flag follows.
    CHECK(om::rptr::cliClockAlreadySet("clock sync", text));
    CHECK(!om::rptr::cliClockAlreadySet("advert", text));
    CHECK(!om::rptr::cliClockAlreadySet("clock", text));
    CHECK(!om::rptr::cliClockAlreadySet("clock sync", "OK - clock set: 12:00 - 1/1/2026 UTC"));
    // A plain "OK" (every `set` that has nothing to add) parses as a CLI answer at the wire level too.
    CHECK(answerText(kAnsOk, text, sizeof(text)));
    CHECK_STR(text, "OK");
}

void testCliAnswerKinds() {
    CHECK(om::rptr::cliAnswerKind("OK") == om::rptr::CliAnswer::Ok);
    CHECK(om::rptr::cliAnswerKind("OK - Advert sent") == om::rptr::CliAnswer::Ok);
    CHECK(om::rptr::cliAnswerKind("OK - repeat is now OFF") == om::rptr::CliAnswer::Ok);
    CHECK(om::rptr::cliAnswerKind("ok") == om::rptr::CliAnswer::Ok);
    CHECK(om::rptr::cliAnswerKind("Error, bad chars") == om::rptr::CliAnswer::Error);
    CHECK(om::rptr::cliAnswerKind("ERR: clock cannot go backwards") == om::rptr::CliAnswer::Error);
    CHECK(om::rptr::cliAnswerKind("??: powersaving") == om::rptr::CliAnswer::Unknown);
    CHECK(om::rptr::cliAnswerKind("") == om::rptr::CliAnswer::Unknown);
    CHECK(om::rptr::cliAnswerKind(nullptr) == om::rptr::CliAnswer::Unknown);
}

void testCliLines() {
    char line[192];
    // Name: the 23-byte cap applies when the position is SHARED (32 - 9), 31 when it is not.
    CHECK_EQ(om::rptr::cliName(line, sizeof(line), "ABCDEFGHIJKLMNOPQRSTUVW", true),
             (int)strlen("set name ABCDEFGHIJKLMNOPQRSTUVW"));   // 23 chars
    CHECK_STR(line, "set name ABCDEFGHIJKLMNOPQRSTUVW");
    CHECK_EQ(om::rptr::cliName(line, sizeof(line), "ABCDEFGHIJKLMNOPQRSTUVWX", true), 0);        // 24 chars
    CHECK_STR(line, "");
    CHECK(om::rptr::cliName(line, sizeof(line), "ABCDEFGHIJKLMNOPQRSTUVWXY", false) > 0);       // 25, not shared
    CHECK_EQ(om::rptr::cliName(line, sizeof(line), "ABCDEFGHIJKLMNOPQRSTUVWXYZ012345", false), 0);  // 32 > 31
    // The characters the repeater's own isValidName refuses. S529 M4: UTF-8 is NOT refused — MeshCore names
    // are UTF-8, so "aé" is a valid name and so is a 4-byte emoji.
    CHECK_EQ(om::rptr::cliName(line, sizeof(line), "a[b", true), 0);
    CHECK_EQ(om::rptr::cliName(line, sizeof(line), "a]b", true), 0);
    CHECK_EQ(om::rptr::cliName(line, sizeof(line), "a\\b", true), 0);
    CHECK_EQ(om::rptr::cliName(line, sizeof(line), "a:b", true), 0);
    CHECK_EQ(om::rptr::cliName(line, sizeof(line), "a,b", true), 0);
    CHECK_EQ(om::rptr::cliName(line, sizeof(line), "a?b", true), 0);
    CHECK_EQ(om::rptr::cliName(line, sizeof(line), "a*b", true), 0);
    CHECK_EQ(om::rptr::cliName(line, sizeof(line), "a\tb", true), 0);
    CHECK(om::rptr::cliName(line, sizeof(line), "a\xC3\xA9", true) > 0);   // 2-byte UTF-8, 3 bytes
    CHECK_STR(line, "set name a\xC3\xA9");
    CHECK(om::rptr::cliName(line, sizeof(line), "A\xF0\x9F\x98\x80", true) > 0);   // 1 + 4-byte emoji = 5
    CHECK_STR(line, "set name A\xF0\x9F\x98\x80");
    // The cap is BYTES: 19 ASCII + the emoji = 23 fits the shared cap, 20 + 4 = 24 is refused; 27 + 4 = 31
    // fits the unshared cap and 28 + 4 = 32 is refused. The editor refuses the WHOLE emoji at the cap.
    char name23[24];
    memset(name23, 'A', 19);
    memcpy(name23 + 19, "\xF0\x9F\x98\x80", 4);
    name23[23] = '\0';
    CHECK(om::rptr::cliName(line, sizeof(line), name23, true) > 0);
    char name24[25];
    memset(name24, 'A', 20);
    memcpy(name24 + 20, "\xF0\x9F\x98\x80", 4);
    name24[24] = '\0';
    CHECK_EQ(om::rptr::cliName(line, sizeof(line), name24, true), 0);
    char name31[32];
    memset(name31, 'A', 27);
    memcpy(name31 + 27, "\xF0\x9F\x98\x80", 4);
    name31[31] = '\0';
    CHECK(om::rptr::cliName(line, sizeof(line), name31, false) > 0);
    char name32[33];
    memset(name32, 'A', 28);
    memcpy(name32 + 28, "\xF0\x9F\x98\x80", 4);
    name32[32] = '\0';
    CHECK_EQ(om::rptr::cliName(line, sizeof(line), name32, false), 0);
    CHECK_EQ(om::rptr::cliName(line, sizeof(line), "", true), 0);

    // Owner: S526 v104, an empty owner CLEARS the field ("set owner.info " with the space, CommonCLI.cpp:577);
    // a newline becomes the repeater's '|' so the round trip is lossless.
    CHECK_EQ(om::rptr::cliOwner(line, sizeof(line), ""), (int)strlen("set owner.info "));
    CHECK_STR(line, "set owner.info ");
    CHECK_EQ(om::rptr::cliOwner(line, sizeof(line), "ops\nTestBox"),
             (int)strlen("set owner.info ops|TestBox"));
    CHECK_STR(line, "set owner.info ops|TestBox");
    // S529 M4: owner info is free text too; a 4-byte emoji passes through byte-for-byte.
    CHECK(om::rptr::cliOwner(line, sizeof(line), "ops \xF0\x9F\x98\x80") > 0);
    CHECK_STR(line, "set owner.info ops \xF0\x9F\x98\x80");

    // Position: five decimals, and the two lines joined exactly as cliRadioApply joins its two.
    CHECK_EQ(om::rptr::cliLat(line, sizeof(line), 46250000), (int)strlen("set lat 46.25000"));
    CHECK_STR(line, "set lat 46.25000");
    CHECK_EQ(om::rptr::cliLon(line, sizeof(line), -14500000), (int)strlen("set lon -14.50000"));
    CHECK_STR(line, "set lon -14.50000");
    CHECK(om::rptr::cliPosition(line, sizeof(line), 46250000, 14500000) > 0);
    CHECK_STR(line, "set lat 46.25000 \xC2\xB7 set lon 14.50000");
    CHECK_EQ(om::rptr::cliLat(line, sizeof(line), 91000000), 0);     // beyond 90 degrees
    CHECK_EQ(om::rptr::cliLon(line, sizeof(line), 181000000), 0);    // beyond 180 degrees

    // + / - on TX power: clamped to 1..22, because upstream stores atoi() straight into an int8_t.
    CHECK_EQ(om::rptr::cliTx(line, sizeof(line), 0), (int)strlen("set tx 1"));
    CHECK_STR(line, "set tx 1");
    CHECK_EQ(om::rptr::cliTx(line, sizeof(line), 23), (int)strlen("set tx 22"));
    CHECK_STR(line, "set tx 22");
    CHECK_EQ(om::rptr::cliTx(line, sizeof(line), 20), (int)strlen("set tx 20"));
    CHECK_STR(line, "set tx 20");

    // Repeat and power save: the exact lines the repeater's parser matches ("powersaving" has NO "set " prefix).
    CHECK_EQ(om::rptr::cliRepeat(line, sizeof(line), false), (int)strlen("set repeat off"));
    CHECK_STR(line, "set repeat off");
    CHECK_EQ(om::rptr::cliPowerSaving(line, sizeof(line), true), (int)strlen("powersaving on"));
    CHECK_STR(line, "powersaving on");
    CHECK_EQ(om::rptr::cliPowerSaving(line, sizeof(line), false), (int)strlen("powersaving off"));
    CHECK_STR(line, "powersaving off");

    // The action rows: one line each, and a reboot that says so.
    CHECK_STR(om::rptr::setRowActionCmd((int)om::rptr::SetRow::AdvertLocal), "advert.zerohop");
    CHECK_STR(om::rptr::setRowActionCmd((int)om::rptr::SetRow::AdvertFlood), "advert");
    CHECK_STR(om::rptr::setRowActionCmd((int)om::rptr::SetRow::ClockSync), "clock sync");
    CHECK_STR(om::rptr::setRowActionCmd((int)om::rptr::SetRow::Reboot), "reboot");
    CHECK(om::rptr::setRowActionCmd((int)om::rptr::SetRow::Name) == nullptr);
}

void testCliTypedPosition() {
    int32_t lat = 0, lon = 0;
    CHECK(om::rptr::cliParseTypedPosition("46.25,14.5", &lat, &lon));
    CHECK_EQ(lat, 46250000);
    CHECK_EQ(lon, 14500000);
    CHECK(om::rptr::cliParseTypedPosition("46.25, 14.5", &lat, &lon));       // one space after the comma
    CHECK(om::rptr::cliParseTypedPosition(" -46.25 , -14.5 ", &lat, &lon));  // spaces a paste leaves behind
    CHECK_EQ(lat, -46250000);
    CHECK_EQ(lon, -14500000);
    // S516 (EST-473): more decimals than the CLI's 5-decimal form. The 7th digit is ROUNDED away, never truncated
    // (core/rptr_model.cpp:629-637), so "46.1234567" is 46.123457 and not 46.123456.
    CHECK(om::rptr::cliParseTypedPosition("46.1234567, 14.4", &lat, &lon));
    CHECK_EQ(lat, 46123457);
    CHECK_EQ(lon, 14400000);
    CHECK(!om::rptr::cliParseTypedPosition("46.25", &lat, &lon));       // no comma
    CHECK(!om::rptr::cliParseTypedPosition("46.25,", &lat, &lon));      // empty half
    CHECK(!om::rptr::cliParseTypedPosition(",14.5", &lat, &lon));
    CHECK(!om::rptr::cliParseTypedPosition("95.0,14.5", &lat, &lon));   // latitude out of range
    CHECK(!om::rptr::cliParseTypedPosition("46.25,195.0", &lat, &lon));
    CHECK(!om::rptr::cliParseTypedPosition("abc,14.5", &lat, &lon));
    CHECK(!om::rptr::cliParseTypedPosition("", &lat, &lon));
}

void testConfirmWords() {
    char text[192];
    // Every change names the exact line, and the value the row shows now (EST-470 item 3).
    CHECK(om::rptr::confirmWriteText(text, sizeof(text), "set tx 20", "22 dBm") > 0);
    CHECK_STR(text, "Send \"set tx 20\"? The repeater says 22 dBm now.");
    CHECK(om::rptr::confirmWriteText(text, sizeof(text), "powersaving on", "off") > 0);
    CHECK_STR(text, "Send \"powersaving on\"? The repeater says off now.");
    // S516 (EST-473): NO value → the line alone. An ACTION row (advert, clock sync) has no current value at all,
    // and a row not read yet has an unknown one; "The repeater says nothing now" was neither.
    CHECK(om::rptr::confirmWriteText(text, sizeof(text), "set tx 20", "") > 0);
    CHECK_STR(text, "Send \"set tx 20\"?");   // a row not read yet
    CHECK(om::rptr::confirmWriteText(text, sizeof(text), "advert", nullptr) > 0);
    CHECK_STR(text, "Send \"advert\"?");
    CHECK(om::rptr::confirmWriteText(text, sizeof(text), "clock sync", "") > 0);
    CHECK_STR(text, "Send \"clock sync\"?");
    CHECK_EQ(om::rptr::confirmWriteText(text, sizeof(text), "", "22 dBm"), 0);
    CHECK_EQ(om::rptr::confirmWriteText(text, sizeof(text), nullptr, nullptr), 0);

    // Reboot: one confirm, with the exact sentence the ticket asks for.
    CHECK(om::rptr::confirmRebootText(text, sizeof(text), "TEST-RPT-A") > 0);
    CHECK_STR(text, "Reboot TEST-RPT-A? It is off the mesh for ~10 s.");
    CHECK(om::rptr::confirmRebootText(text, sizeof(text), "") > 0);
    CHECK_STR(text, "Reboot the repeater? It is off the mesh for ~10 s.");
}

void testCliPending() {
    // ONE line in flight: nothing else may be sent while it is used.
    om::rptr::CliPending p;
    CHECK(!p.used);
    CHECK(p.canSend());
    CHECK(p.tick(0) == om::rptr::CliEvent::Idle);
    p.begin("set tx 20", (uint8_t)om::rptr::SetRow::TxPower, false, 1000, 8000);
    CHECK(p.used);
    CHECK(!p.canSend());
    CHECK_EQ(p.row, (uint8_t)om::rptr::SetRow::TxPower);
    CHECK(!p.isRead);
    CHECK_STR(p.line, "set tx 20");
    CHECK(!p.late);
    CHECK(p.tick(8999) == om::rptr::CliEvent::Waiting);
    // S516 (EST-474): the deadline does NOT release the line. It opens ONE more deadline of the same length.
    CHECK(p.tick(9000) == om::rptr::CliEvent::TimedOut);   // the deadline is inclusive, exactly 8 s after it went out
    CHECK(p.late);
    CHECK(p.used);
    CHECK(!p.canSend());
    CHECK_EQ(p.deadlineMs, 17000u);
    CHECK(p.tick(16999) == om::rptr::CliEvent::Waiting);
    CHECK(p.tick(17000) == om::rptr::CliEvent::Closed);    // the window's end is inclusive too
    CHECK(!p.used);
    CHECK(!p.late);
    CHECK(p.canSend());
    CHECK_STR(p.line, "");
    // The 32-bit wrap is a signed difference, like every other window in this tree.
    om::rptr::CliPending q;
    q.begin("get tx", (uint8_t)om::rptr::SetRow::TxPower, true, 0xFFFFFF00u, 8000);
    CHECK(q.tick(0x1000u) == om::rptr::CliEvent::Waiting);   // 0xFFFFFF00 + 8000 wraps to 0x1E40
    CHECK(q.tick(0x2000u) == om::rptr::CliEvent::TimedOut);  // past the wrapped deadline
    CHECK_EQ(q.deadlineMs, 0x3D80u);                         // 0x1E40 + 8000, one more deadline
    CHECK(q.tick(0x3000u) == om::rptr::CliEvent::Waiting);
    CHECK(q.tick(0x4000u) == om::rptr::CliEvent::Closed);
    CHECK(om::rptr::setRowIsText((int)om::rptr::SetRow::Position));
    CHECK(!om::rptr::setRowIsText((int)om::rptr::SetRow::Repeat));
    CHECK(om::rptr::setRowIsToggle((int)om::rptr::SetRow::PowerSave));
    CHECK(om::rptr::setRowIsStepper((int)om::rptr::SetRow::TxPower));
    CHECK(om::rptr::setRowIsAction((int)om::rptr::SetRow::Reboot));
    CHECK_STR(om::rptr::setRowLabel((int)om::rptr::SetRow::Owner), "Owner info");
    CHECK_STR(om::rptr::setRowLabel(99), "");
}

// S516 (EST-474): a repeater's LATE answer must not fill the wrong row. Every instant below is exact, and the
// routing is the shell's own: `settingsApplyRead(&s, p.line, reply)` is the call onCliAnswer makes with the slot
// that holds the line, so these cases pin the real code path, not a copy of it.
void testLateAnswerWindow() {
    using om::rptr::CliEvent;
    using om::rptr::CliPending;
    using om::rptr::SetRow;

    // (1) THE CASE EST-473 § 6a FOUND: "get tx" times out, its answer "> 14" arrives INSIDE the window. It fills TX
    // power, Position is untouched, and only then may the held "get lat" go out.
    {
        CliPending p;
        om::rptr::Settings s;
        p.begin("get tx", (uint8_t)SetRow::TxPower, true, 1000, 8000);
        CHECK(p.tick(9000) == CliEvent::TimedOut);
        CHECK(!p.canSend());   // "get lat" is HELD: the slot is still the timed-out line's
        CHECK(p.used);
        CHECK(p.late);
        CHECK_STR(p.line, "get tx");
        CHECK_EQ(p.row, (uint8_t)SetRow::TxPower);
        CHECK(p.isRead);
        // The slow answer, at 12000, is still inside the window -> the TIMED-OUT line's row.
        CHECK(om::rptr::settingsApplyRead(&s, p.line, "> 14"));
        CHECK(s.txOk);
        CHECK_EQ(s.tx, 14);
        CHECK(!s.latOk);   // Position untouched
        CHECK(!s.lonOk);
        CHECK(p.tick(12000) == CliEvent::Waiting);   // the window is still open after the answer arrived
        p.clear();                                    // what onCliAnswer does with the line it answered
        CHECK(p.canSend());                           // and only now ...
        p.begin("get lat", (uint8_t)SetRow::Position, true, 12000, 8000);   // ... the held line goes out
        CHECK_STR(p.line, "get lat");
        CHECK_EQ(p.sentMs, 12000u);
        CHECK_EQ(p.deadlineMs, 20000u);   // its OWN deadline starts when it is sent, never at the old window
    }
    // (1b) a late answer to a CHANGE still knows it is a change: the shell shows its notice and re-reads the row.
    {
        CliPending p;
        p.begin("set tx 20", (uint8_t)SetRow::TxPower, false, 1000, 8000);
        CHECK(p.tick(9000) == CliEvent::TimedOut);
        CHECK(!p.isRead);
        CHECK_STR(p.line, "set tx 20");
        CHECK_EQ(p.row, (uint8_t)SetRow::TxPower);
        p.clear();
    }

    // (2) the window closes with NO answer: the held line goes at the window's end and the timed-out row stays
    // "no answer" (nothing applied, still unread).
    {
        CliPending p;
        om::rptr::Settings s;
        p.begin("get tx", (uint8_t)SetRow::TxPower, true, 1000, 8000);
        CHECK(p.tick(9000) == CliEvent::TimedOut);
        CHECK(p.tick(12000) == CliEvent::Waiting);
        CHECK(p.tick(16999) == CliEvent::Waiting);
        CHECK(!p.canSend());
        CHECK(p.tick(17000) == CliEvent::Closed);   // exactly one more deadline, then release
        CHECK(!p.used);
        CHECK(p.canSend());                          // the held "get lat" may go NOW
        CHECK(!s.txOk);                              // the row keeps "no answer" (nothing was applied)
        CHECK(!s.latOk);
        CHECK_STR(p.line, "");
        p.begin("get lat", (uint8_t)SetRow::Position, true, 17000, 8000);
        CHECK_STR(p.line, "get lat");
    }

    // (3) an answer AFTER the window, while the held line is in flight, is the HELD line's (unchanged behaviour).
    {
        CliPending p;
        om::rptr::Settings s;
        p.begin("get tx", (uint8_t)SetRow::TxPower, true, 1000, 8000);
        CHECK(p.tick(9000) == CliEvent::TimedOut);
        CHECK(p.tick(17000) == CliEvent::Closed);
        p.begin("get lat", (uint8_t)SetRow::Position, true, 17000, 8000);
        CHECK_STR(p.line, "get lat");
        CHECK(om::rptr::settingsApplyRead(&s, p.line, "> 46.25000"));   // the held line's answer
        CHECK(s.latOk);
        CHECK_EQ(s.latE6, 46250000);
        CHECK(!s.txOk);   // TX's row keeps saying nothing
    }

    // (4) logout / leaving the repeater clears the window: no stale answer can land in a later session.
    {
        CliPending p;
        p.begin("get tx", (uint8_t)SetRow::TxPower, true, 1000, 8000);
        CHECK(p.tick(9000) == CliEvent::TimedOut);
        CHECK(p.late);
        p.clear();   // logout()
        CHECK(!p.used);
        CHECK(!p.late);
        CHECK(p.canSend());
        CHECK_STR(p.line, "");
        CHECK(p.tick(9000) == CliEvent::Idle);
        p.begin("get name", (uint8_t)SetRow::Name, true, 9000, 8000);   // a fresh session, a fresh deadline
        CHECK_EQ(p.deadlineMs, 17000u);
        CHECK(p.tick(17000) == CliEvent::TimedOut);
    }

    // (5) TWO timeouts in a row: one window per timed-out line, never stacked, and each keeps that line's identity.
    {
        CliPending p;
        om::rptr::Settings s;
        p.begin("get tx", (uint8_t)SetRow::TxPower, true, 1000, 8000);
        CHECK(p.tick(9000) == CliEvent::TimedOut);
        CHECK(p.tick(17000) == CliEvent::Closed);
        p.begin("get lat", (uint8_t)SetRow::Position, true, 17000, 8000);   // the held line
        CHECK(p.tick(25000) == CliEvent::TimedOut);                          // its OWN deadline
        CHECK_EQ(p.deadlineMs, 33000u);                                      // ONE estimate, never two stacked
        CHECK(p.late);
        CHECK_STR(p.line, "get lat");
        CHECK_EQ(p.row, (uint8_t)SetRow::Position);
        CHECK(om::rptr::settingsApplyRead(&s, p.line, "> 46.25000"));        // the SECOND line's own answer
        CHECK(s.latOk);
        CHECK(!s.txOk);   // the first line's row is still the untrusted one
        p.clear();
        CHECK(p.canSend());
        CHECK(p.tick(33000) == CliEvent::Idle);
    }
}

// S529 round J: the late STATUS answer. v121 cleared s_statusPending at the deadline, so a response that arrived
// 3 s later was dropped and the page kept saying "No status yet". The rule now matches a CLI line's late window:
// Pending until the deadline, Late for one more deadline (kStatusLateMs = 8000), then Closed.
void testStatusPendingWindow() {
    using om::rptr::StatusPending;
    using om::rptr::StatusWait;

    StatusPending p;
    CHECK(!p.used);
    CHECK(p.phase(0) == StatusWait::Idle);
    CHECK(!p.accepts(0));
    p.begin(1000, 8000, om::rptr::kStatusLateMs);
    CHECK(p.used);
    CHECK_EQ(p.sentMs, 1000u);
    CHECK_EQ(p.deadlineMs, 9000u);
    CHECK_EQ(p.lateEndMs, 17000u);            // one more deadline of 8000 ms
    CHECK(p.phase(8999) == StatusWait::Pending);
    CHECK(p.accepts(8999));
    CHECK(!p.releasesAutomatic(8999));        // the automatic lines still wait inside the deadline

    // The deadline itself opens the late window. The automatic lines (clock sync, read ladder) go NOW, exactly as
    // v104/v121 did — they never wait for the late window's end.
    CHECK(p.phase(9000) == StatusWait::Late);
    CHECK(p.accepts(9000));
    CHECK(p.releasesAutomatic(9000));         // ARMED vs "wait for lateEnd": want true here

    // THE REPORT: a status reply 3 s after the deadline is still accepted.
    CHECK(p.phase(12000) == StatusWait::Late);
    CHECK(p.accepts(12000));
    // ARMED against v121: its rule was "inside the deadline only", so this exact reply was dropped.
    {
        auto v121_accepts = [](uint32_t now, uint32_t deadline) { return (int32_t)(now - deadline) < 0; };
        CHECK(!v121_accepts(12000, 9000));    // v121: got dropped (false)
        CHECK(p.accepts(12000));              // v122: got accepted (true)
    }
    // An answer clears the slot: no later reply can be taken as the same one.
    p.clear();
    CHECK(!p.used);
    CHECK(p.phase(12000) == StatusWait::Idle);
    CHECK(!p.accepts(12000));

    // After the window: dropped even before tick() gets a pass (the radio task may see the boundary first).
    StatusPending z;
    z.begin(1000, 8000, om::rptr::kStatusLateMs);
    CHECK(z.phase(16999) == StatusWait::Late);
    CHECK(z.accepts(16999));
    CHECK(z.phase(17000) == StatusWait::Closed);   // the window's end is exclusive
    CHECK(!z.accepts(17000));                      // ARMED: v121 also dropped this one; v122 wants Closed
    CHECK(z.tick(17000) == StatusWait::Closed);    // closed exactly once ...
    CHECK(!z.used);
    CHECK(z.phase(17001) == StatusWait::Idle);
    CHECK(!z.accepts(17001));
    CHECK(z.tick(17001) == StatusWait::Idle);      // ... never again

    // A new `r` REPLACES an old pending/late request with its own sent/deadline/late end.
    StatusPending q;
    q.begin(1000, 8000, om::rptr::kStatusLateMs);
    q.begin(5000, 8000, om::rptr::kStatusLateMs);
    CHECK_EQ(q.sentMs, 5000u);
    CHECK_EQ(q.deadlineMs, 13000u);
    CHECK_EQ(q.lateEndMs, 21000u);
    CHECK(q.phase(12999) == StatusWait::Pending);
    CHECK(q.phase(13000) == StatusWait::Late);

    // The 32-bit wrap is a signed difference, like every other window in this tree.
    StatusPending w;
    w.begin(0xFFFFFF00u, 8000, om::rptr::kStatusLateMs);
    CHECK_EQ(w.deadlineMs, 0x00001E40u);
    CHECK_EQ(w.lateEndMs, 0x00003D80u);
    CHECK(w.phase(0x1000u) == StatusWait::Pending);
    CHECK(w.phase(0x2000u) == StatusWait::Late);
    CHECK(w.phase(0x4000u) == StatusWait::Closed);
}

// --------------------------------------------------------------------------------------------- junk pass
void testJunk() {
    uint32_t s = 0x12345678u;
    auto next = [&]() {
        s = s * 1664525u + 1013904223u;
        return (uint8_t)(s >> 24);
    };
    for (int round = 0; round < 4000; round++) {
        uint8_t buf[200];
        const size_t len = (size_t)(next() % sizeof(buf)) + 1;
        for (size_t i = 0; i < len; i++) buf[i] = next();
        meshcore::View v;
        if (!meshcore::decode(buf, len, &v)) continue;
        om::rptr::Found f;
        om::rptr::parseScanAnswer(v, 0x11223344u, 0, &f);
        uint8_t plain[200];
        size_t plain_len = 0;
        om::rptr::openResponse(g_self, g_a, g_secret, v, plain, sizeof(plain), &plain_len);
        om::rptr::LoginAnswer a;
        if (plain_len > 0) om::rptr::parseLoginAnswer(plain, plain_len, &a);
        om::rptr::Status st;
        if (plain_len > 0) om::rptr::parseStatusAnswer(plain, plain_len, &st);
        // EST-470: the CLI path reads lengths straight off the air too (a TXT_MSG from any node may be offered to
        // openCliAnswer), and the answer's text is a C string built from those bytes.
        size_t cli_len = 0;
        if (om::rptr::openCliAnswer(g_self, g_a, g_secret, v, plain, sizeof(plain), &cli_len) && cli_len > 0) {
            om::rptr::CliReply reply;
            if (om::rptr::parseCliReply(plain, cli_len, &reply)) {
                om::rptr::Settings s2;
                (void)om::rptr::settingsApplyRead(&s2, om::rptr::kCliGetOwner, reply.text);
                (void)om::rptr::cliAnswerKind(reply.text);
            }
        }
        (void)om::rptr::parseCliReply(plain, plain_len, nullptr);
    }
    CHECK(true);   // reaching here without a sanitizer report is the test
}

// S527 rB: every new row's command words, the range check, the two "never sends" rules and the read ladder.
void testRptr2bRows() {
    using om::rptr::SetRow;
    char line[192];

    // --- the ladder, in order, then one null ------------------------------------------------
    const char* const want[23] = {
        om::rptr::kCliGetName, om::rptr::kCliGetLat, om::rptr::kCliGetLon, om::rptr::kCliGetRepeat,
        om::rptr::kCliGetTx, om::rptr::kCliGetRadio, om::rptr::kCliGetOwner, om::rptr::kCliPowerSavingRead,
        om::rptr::kCliGetRxDelay, om::rptr::kCliGetTxDelay, om::rptr::kCliGetDirectTxDelay, om::rptr::kCliGetAf,
        om::rptr::kCliGetFloodMax, om::rptr::kCliGetLoopDetect, om::rptr::kCliGetMultiAcks,
        om::rptr::kCliGetAdvertInterval, om::rptr::kCliGetFloodAdvertInterval, om::rptr::kCliGetPathHash,
        om::rptr::kCliGetIntThresh, om::rptr::kCliGetAgcReset, om::rptr::kCliGetCad, om::rptr::kCliGetRxGain,
        om::rptr::kCliGetDutycycle};
    for (int i = 0; i < 23; ++i) CHECK_STR(om::rptr::setReadCmd(i), want[i]);
    CHECK(om::rptr::setReadCmd(23) == nullptr);

    // --- every new get word ----------------------------------------------------------------
    CHECK_STR(om::rptr::setRowReadCmd((int)SetRow::RadioFreq), "get radio");
    CHECK_STR(om::rptr::setRowReadCmd((int)SetRow::RxDelay), "get rxdelay");
    CHECK_STR(om::rptr::setRowReadCmd((int)SetRow::TxDelay), "get txdelay");
    CHECK_STR(om::rptr::setRowReadCmd((int)SetRow::DirectTxDelay), "get direct.txdelay");
    CHECK_STR(om::rptr::setRowReadCmd((int)SetRow::Af), "get af");
    CHECK_STR(om::rptr::setRowReadCmd((int)SetRow::FloodMax), "get flood.max");
    CHECK_STR(om::rptr::setRowReadCmd((int)SetRow::LoopDetect), "get loop.detect");
    CHECK_STR(om::rptr::setRowReadCmd((int)SetRow::MultiAcks), "get multi.acks");
    CHECK_STR(om::rptr::setRowReadCmd((int)SetRow::AdvertInterval), "get advert.interval");
    CHECK_STR(om::rptr::setRowReadCmd((int)SetRow::FloodAdvertInterval), "get flood.advert.interval");
    CHECK_STR(om::rptr::setRowReadCmd((int)SetRow::PathHash), "get path.hash.mode");
    CHECK_STR(om::rptr::setRowReadCmd((int)SetRow::IntThresh), "get int.thresh");
    CHECK_STR(om::rptr::setRowReadCmd((int)SetRow::AgcReset), "get agc.reset.interval");
    CHECK_STR(om::rptr::setRowReadCmd((int)SetRow::Cad), "get cad");
    CHECK_STR(om::rptr::setRowReadCmd((int)SetRow::RxGain), "get radio.rxgain");
    CHECK_STR(om::rptr::setRowReadCmd((int)SetRow::Dutycycle), "get dutycycle");

    // --- every new set word, built exactly -------------------------------------------------
    CHECK_STR((om::rptr::cliRxDelay(line, sizeof(line), 1.5), line), "set rxdelay 1.5");
    CHECK_STR((om::rptr::cliTxDelay(line, sizeof(line), 2), line), "set txdelay 2");
    CHECK_STR((om::rptr::cliDirectTxDelay(line, sizeof(line), 0), line), "set direct.txdelay 0");
    CHECK_STR((om::rptr::cliAf(line, sizeof(line), 9), line), "set af 9");
    CHECK_STR((om::rptr::cliFloodMax(line, sizeof(line), 64), line), "set flood.max 64");
    CHECK_STR((om::rptr::cliLoopDetect(line, sizeof(line), 3), line), "set loop.detect strict");
    CHECK_STR((om::rptr::cliMultiAcks(line, sizeof(line), true), line), "set multi.acks 1");
    CHECK_STR((om::rptr::cliAdvertInterval(line, sizeof(line), 60), line), "set advert.interval 60");
    CHECK_STR((om::rptr::cliFloodAdvertInterval(line, sizeof(line), 3), line),
              "set flood.advert.interval 3");
    CHECK_STR((om::rptr::cliPathHash(line, sizeof(line), 2), line), "set path.hash.mode 2");
    CHECK_STR((om::rptr::cliIntThresh(line, sizeof(line), 255), line), "set int.thresh 255");
    CHECK_STR((om::rptr::cliAgcReset(line, sizeof(line), 1020), line), "set agc.reset.interval 1020");
    CHECK_STR((om::rptr::cliCad(line, sizeof(line), true), line), "set cad on");
    CHECK_STR((om::rptr::cliRxGain(line, sizeof(line), false), line), "set radio.rxgain off");
    CHECK_STR((om::rptr::cliDutycycle(line, sizeof(line), 100), line), "set dutycycle 100");

    // --- ranges: below-min and above-max refused, both ends accepted, on FOUR rows ---------
    CHECK_EQ(om::rptr::cliRxDelay(line, sizeof(line), -0.1), 0);
    CHECK_EQ(om::rptr::cliRxDelay(line, sizeof(line), 20.1), 0);
    CHECK(om::rptr::cliRxDelay(line, sizeof(line), 0) > 0);
    CHECK(om::rptr::cliRxDelay(line, sizeof(line), 20) > 0);
    CHECK_EQ(om::rptr::cliFloodMax(line, sizeof(line), 65), 0);
    CHECK(om::rptr::cliFloodMax(line, sizeof(line), 0) > 0);
    CHECK(om::rptr::cliFloodMax(line, sizeof(line), 64) > 0);
    CHECK_EQ(om::rptr::cliAdvertInterval(line, sizeof(line), 59), 0);
    CHECK_EQ(om::rptr::cliAdvertInterval(line, sizeof(line), 241), 0);
    CHECK(om::rptr::cliAdvertInterval(line, sizeof(line), 0) > 0);
    CHECK(om::rptr::cliAdvertInterval(line, sizeof(line), 60) > 0);
    CHECK(om::rptr::cliAdvertInterval(line, sizeof(line), 240) > 0);
    CHECK_EQ(om::rptr::cliFloodAdvertInterval(line, sizeof(line), 2), 0);
    CHECK_EQ(om::rptr::cliFloodAdvertInterval(line, sizeof(line), 169), 0);
    CHECK(om::rptr::cliFloodAdvertInterval(line, sizeof(line), 3) > 0);
    CHECK(om::rptr::cliFloodAdvertInterval(line, sizeof(line), 168) > 0);
    CHECK_EQ(om::rptr::cliDutycycle(line, sizeof(line), 0.9), 0);
    CHECK_EQ(om::rptr::cliDutycycle(line, sizeof(line), 100.1), 0);
    CHECK(om::rptr::cliDutycycle(line, sizeof(line), 1) > 0);
    CHECK(om::rptr::cliDutycycle(line, sizeof(line), 100) > 0);
    // The typed draft goes through the same gate: "21" for rxdelay is refused, "20" is sent.
    CHECK_EQ(om::rptr::buildSetLine((int)SetRow::RxDelay, "21", line, sizeof(line)), 0);
    CHECK(om::rptr::buildSetLine((int)SetRow::RxDelay, "1.5", line, sizeof(line)) > 0);
    CHECK_STR(line, "set rxdelay 1.5");

    // --- path.hash.mode: a CONFIRM, never a bare send -------------------------------------
    CHECK(om::rptr::setRowIsConfirm((int)SetRow::PathHash));
    CHECK(om::rptr::setRowActionCmd((int)SetRow::PathHash) == nullptr);
    CHECK(!om::rptr::setRowIsAction((int)SetRow::PathHash));
    CHECK(om::rptr::confirmPathHashText(line, sizeof(line), 0) > 0);
    CHECK_STR(line, "Change path hash mode to 1 byte? Older repeaters (before 1.14) cannot route 2- and 3-byte paths.");
    CHECK(om::rptr::confirmPathHashText(line, sizeof(line), 2) > 0);
    CHECK_STR(line, "Change path hash mode to 3 bytes? Older repeaters (before 1.14) cannot route 2- and 3-byte paths.");

    // --- a RADIO row never sends -----------------------------------------------------------
    CHECK(om::rptr::setRowIsReadOnly((int)SetRow::RadioFreq));
    CHECK(om::rptr::setRowIsReadOnly((int)SetRow::RadioCr));
    CHECK(!om::rptr::setRowIsText((int)SetRow::RadioFreq));   // Enter cannot open an edit
    CHECK(om::rptr::setRowActionCmd((int)SetRow::RadioFreq) == nullptr);
    CHECK(om::rptr::setRowRangeText((int)SetRow::RadioFreq) == nullptr);

    // --- reads -> values -> the glass ------------------------------------------------------
    om::rptr::Settings st;
    CHECK(om::rptr::settingsApplyRead(&st, om::rptr::kCliGetRadio, "> 869.618,62.5,8,8"));
    CHECK(st.radioOk);
    CHECK_STR(st.radioFreq, "869.618");
    CHECK_STR(st.radioBw, "62.5");
    CHECK_EQ(st.radioSf, 8);
    CHECK_EQ(st.radioCr, 8);
    CHECK(om::rptr::settingsRowValue(st, (int)SetRow::RadioSf, line, sizeof(line)));
    CHECK_STR(line, "SF 8");
    CHECK(om::rptr::settingsApplyRead(&st, om::rptr::kCliGetRxDelay, "> 1.5"));
    CHECK(om::rptr::settingsApplyRead(&st, om::rptr::kCliGetTxDelay, "> 2"));
    CHECK(om::rptr::settingsApplyRead(&st, om::rptr::kCliGetDirectTxDelay, "> 0"));
    CHECK(om::rptr::settingsApplyRead(&st, om::rptr::kCliGetAf, "> 9"));
    CHECK(om::rptr::settingsApplyRead(&st, om::rptr::kCliGetFloodMax, "> 64"));
    CHECK(om::rptr::settingsApplyRead(&st, om::rptr::kCliGetLoopDetect, "> strict"));
    CHECK(om::rptr::settingsApplyRead(&st, om::rptr::kCliGetMultiAcks, "> 1"));
    CHECK(om::rptr::settingsApplyRead(&st, om::rptr::kCliGetAdvertInterval, "> 60"));
    CHECK(om::rptr::settingsApplyRead(&st, om::rptr::kCliGetFloodAdvertInterval, "> 3"));
    CHECK(om::rptr::settingsApplyRead(&st, om::rptr::kCliGetPathHash, "> 2"));
    CHECK(om::rptr::settingsApplyRead(&st, om::rptr::kCliGetIntThresh, "> 255"));
    CHECK(om::rptr::settingsApplyRead(&st, om::rptr::kCliGetAgcReset, "> 1020"));
    CHECK(om::rptr::settingsApplyRead(&st, om::rptr::kCliGetCad, "> on"));
    CHECK(om::rptr::settingsApplyRead(&st, om::rptr::kCliGetRxGain, "> off"));
    CHECK(om::rptr::settingsApplyRead(&st, om::rptr::kCliGetDutycycle, "> 12.5%"));
    CHECK(om::rptr::settingsRowValue(st, (int)SetRow::RxDelay, line, sizeof(line)));
    CHECK_STR(line, "1.5");
    CHECK(om::rptr::settingsRowValue(st, (int)SetRow::LoopDetect, line, sizeof(line)));
    CHECK_STR(line, "strict");
    CHECK(om::rptr::settingsRowValue(st, (int)SetRow::MultiAcks, line, sizeof(line)));
    CHECK_STR(line, "on");
    CHECK(om::rptr::settingsRowValue(st, (int)SetRow::AdvertInterval, line, sizeof(line)));
    CHECK_STR(line, "60 min");
    CHECK(om::rptr::settingsRowValue(st, (int)SetRow::FloodAdvertInterval, line, sizeof(line)));
    CHECK_STR(line, "3 h");
    CHECK(om::rptr::settingsRowValue(st, (int)SetRow::PathHash, line, sizeof(line)));
    CHECK_STR(line, "2 (3 bytes)");
    CHECK(om::rptr::settingsRowValue(st, (int)SetRow::Dutycycle, line, sizeof(line)));
    CHECK_STR(line, "12.5");
    // A wrong answer never becomes a value.
    CHECK(!om::rptr::settingsApplyRead(&st, om::rptr::kCliGetRadio, "> 1,2,3,4"));
    CHECK(!om::rptr::settingsApplyRead(&st, om::rptr::kCliGetAdvertInterval, "> 59"));
    CHECK(!om::rptr::settingsApplyRead(&st, om::rptr::kCliGetPathHash, "> 3"));
    CHECK_STR(om::rptr::setRowLabel((int)SetRow::Dutycycle), "Duty cycle");
    CHECK_STR(om::rptr::setRowLabel((int)SetRow::Count), "");
}

// S529 round K: Enter on an unread settings row reads THAT row first, then runs the same Enter action on its
// answer. This is the whole decision in core/rptr_model.cpp, tested as a truth table:
// (row kind, has value, read in flight, focus still on the row, sheet open) -> Refuse / StartRead / RunNow / Drop.
void testSettingsEnterRule() {
    using om::rptr::SetRow;
    using om::rptr::SetRowKind;
    using om::rptr::SettingsEnterAction;

    // --- the family mapping, one representative row per family --------------------------------------------
    CHECK(om::rptr::setRowKind((int)SetRow::Name) == SetRowKind::Text);
    CHECK(om::rptr::setRowKind((int)SetRow::Dutycycle) == SetRowKind::Text);
    CHECK(om::rptr::setRowKind((int)SetRow::Repeat) == SetRowKind::Toggle);
    CHECK(om::rptr::setRowKind((int)SetRow::Cad) == SetRowKind::Toggle);
    CHECK(om::rptr::setRowKind((int)SetRow::RxGain) == SetRowKind::Toggle);
    CHECK(om::rptr::setRowKind((int)SetRow::LoopDetect) == SetRowKind::Cycle);
    CHECK(om::rptr::setRowKind((int)SetRow::PathHash) == SetRowKind::Confirm);
    CHECK(om::rptr::setRowKind((int)SetRow::TxPower) == SetRowKind::Stepper);
    CHECK(om::rptr::setRowKind((int)SetRow::AdminPassword) == SetRowKind::Password);
    CHECK(om::rptr::setRowKind((int)SetRow::Reboot) == SetRowKind::Action);
    CHECK(om::rptr::setRowKind((int)SetRow::RadioFreq) == SetRowKind::ReadOnly);
    CHECK(om::rptr::setRowKind((int)SetRow::RadioCr) == SetRowKind::ReadOnly);
    CHECK(om::rptr::setRowKind((int)SetRow::RegionsHeading) == SetRowKind::Region);
    CHECK(om::rptr::setRowKind((int)SetRow::RegionDefault) == SetRowKind::Region);
    CHECK(om::rptr::setRowKind((int)SetRow::RegionHome) == SetRowKind::Region);
    CHECK(om::rptr::setRowKind((int)SetRow::RegionFirst) == SetRowKind::Region);
    CHECK(om::rptr::setRowKind((int)SetRow::AddRegion) == SetRowKind::Region);
    CHECK(om::rptr::setRowKind((int)SetRow::SaveRegions) == SetRowKind::Region);
    CHECK(om::rptr::setRowKind((int)SetRow::Count) == SetRowKind::None);
    CHECK(om::rptr::setRowKind(-1) == SetRowKind::None);

    // Every family that waits for a value has a read line, and every RunNow-with-no-value family does not.
    const int waiting[] = {(int)SetRow::Name, (int)SetRow::RxDelay, (int)SetRow::Repeat,
                           (int)SetRow::MultiAcks, (int)SetRow::LoopDetect, (int)SetRow::PathHash,
                           (int)SetRow::TxPower};
    for (int row : waiting) CHECK(om::rptr::setRowReadCmd(row) != nullptr);
    CHECK(om::rptr::setRowReadCmd((int)SetRow::Reboot) == nullptr);
    CHECK(om::rptr::setRowReadCmd((int)SetRow::AdminPassword) == nullptr);

    // --- the truth table -------------------------------------------------------------------------------------
    // Read-only refuses with or without a value (K3: the four RADIO rows never send).
    CHECK(om::rptr::settingsEnterAction(SetRowKind::ReadOnly, false, false, true, false) ==
          SettingsEnterAction::Refuse);
    CHECK(om::rptr::settingsEnterAction(SetRowKind::ReadOnly, true, false, true, false) ==
          SettingsEnterAction::Refuse);
    // ARMED: v124's Enter body answered "Not read yet; press r to read the values" for these five kinds — the
    // exact refusal this rule replaces with StartRead. Under v124 the got would be Refuse for every line below.
    CHECK(om::rptr::settingsEnterAction(SetRowKind::Text, false, false, true, false) ==
          SettingsEnterAction::StartRead);
    CHECK(om::rptr::settingsEnterAction(SetRowKind::Toggle, false, false, true, false) ==
          SettingsEnterAction::StartRead);
    CHECK(om::rptr::settingsEnterAction(SetRowKind::Cycle, false, false, true, false) ==
          SettingsEnterAction::StartRead);
    CHECK(om::rptr::settingsEnterAction(SetRowKind::Confirm, false, false, true, false) ==
          SettingsEnterAction::StartRead);
    CHECK(om::rptr::settingsEnterAction(SetRowKind::Stepper, false, false, true, false) ==
          SettingsEnterAction::StartRead);
    // A known value runs the EXISTING action, exactly as today.
    for (SetRowKind k : {SetRowKind::Text, SetRowKind::Toggle, SetRowKind::Cycle, SetRowKind::Confirm,
                         SetRowKind::Stepper})
        CHECK(om::rptr::settingsEnterAction(k, true, false, true, false) == SettingsEnterAction::RunNow);
    // No value needed: action, password and region rows act at once (no read line exists to wait for).
    CHECK(om::rptr::settingsEnterAction(SetRowKind::Action, false, false, true, false) ==
          SettingsEnterAction::RunNow);
    CHECK(om::rptr::settingsEnterAction(SetRowKind::Password, false, false, true, false) ==
          SettingsEnterAction::RunNow);
    CHECK(om::rptr::settingsEnterAction(SetRowKind::Region, false, false, true, false) ==
          SettingsEnterAction::RunNow);
    // Another line / read pass owns the radio: refuse (the caller says so) rather than queue a second line.
    CHECK(om::rptr::settingsEnterAction(SetRowKind::Toggle, false, true, true, false) ==
          SettingsEnterAction::Refuse);
    // A pending Enter dies when the focus moved or any sheet/edit opened.
    CHECK(om::rptr::settingsEnterAction(SetRowKind::Toggle, false, false, false, false) ==
          SettingsEnterAction::Drop);
    CHECK(om::rptr::settingsEnterAction(SetRowKind::Text, true, false, false, false) ==
          SettingsEnterAction::Drop);
    CHECK(om::rptr::settingsEnterAction(SetRowKind::Toggle, false, false, true, true) ==
          SettingsEnterAction::Drop);
    CHECK(om::rptr::settingsEnterAction(SetRowKind::Region, false, false, true, true) ==
          SettingsEnterAction::Drop);
    // An unknown row never guesses.
    CHECK(om::rptr::settingsEnterAction(SetRowKind::None, false, false, true, false) ==
          SettingsEnterAction::Refuse);
}

// S529 round L: exactly ONE retry per login request, and none for a manual request. The login sends the status
// request + six lines; each miss gets `Retry` once, then `Stop`; anything manual gets `None`.
void testLoginRetryRule() {
    using om::rptr::RequestRetryAction;
    // ARMED: v124 had no such rule and never retried (got None). The login's first miss must now be Retry.
    CHECK_EQ((int)om::rptr::requestMissAction(true, false), (int)RequestRetryAction::Retry);
    // A second miss is final: no third try.
    CHECK_EQ((int)om::rptr::requestMissAction(true, true), (int)RequestRetryAction::Stop);
    // ARMED: a manual `r`/`a` miss stays manual (None); it must never inherit the login's retry.
    CHECK_EQ((int)om::rptr::requestMissAction(false, false), (int)RequestRetryAction::None);
    CHECK_EQ((int)om::rptr::requestMissAction(false, true), (int)RequestRetryAction::None);
}

void testRptrRegions() {
    using om::rptr::RegionCmd;
    using om::rptr::Settings;
    using om::rptr::SetRow;
    char line[192];

    // --- the command strings, exactly as CommonCLI.cpp:890-1025 parses them -------------------------
    CHECK_STR(om::rptr::kCliRegionListAllowed, "region list allowed");
    CHECK_STR(om::rptr::kCliRegionListDenied, "region list denied");
    CHECK_STR(om::rptr::kCliRegionDefaultRead, "region default");
    CHECK_STR(om::rptr::kCliRegionSave, "region save");
    CHECK_STR(om::rptr::regionReadCmd(0), "region list allowed");
    CHECK_STR(om::rptr::regionReadCmd(1), "region list denied");
    CHECK_STR(om::rptr::regionReadCmd(2), "region default");
    CHECK_STR(om::rptr::regionReadCmd(3), "region");
    CHECK(om::rptr::regionReadCmd(4) == nullptr);
    CHECK_EQ((int)om::rptr::regionCmdKind("region list allowed"), (int)RegionCmd::ListAllowed);
    CHECK_EQ((int)om::rptr::regionCmdKind("region list denied"), (int)RegionCmd::ListDenied);
    CHECK_EQ((int)om::rptr::regionCmdKind("region default"), (int)RegionCmd::DefaultRead);
    CHECK_EQ((int)om::rptr::regionCmdKind("region allowf si"), (int)RegionCmd::AllowFlood);
    CHECK_EQ((int)om::rptr::regionCmdKind("region denyf si"), (int)RegionCmd::DenyFlood);
    CHECK_EQ((int)om::rptr::regionCmdKind("region default si"), (int)RegionCmd::DefaultSet);
    CHECK_EQ((int)om::rptr::regionCmdKind("region default <null>"), (int)RegionCmd::DefaultClear);
    CHECK_EQ((int)om::rptr::regionCmdKind("region save"), (int)RegionCmd::Save);
    CHECK_EQ((int)om::rptr::regionCmdKind("region list other"), (int)RegionCmd::None);
    CHECK(om::rptr::regionCmdIsRead(RegionCmd::ListAllowed));
    CHECK(om::rptr::regionCmdIsRead(RegionCmd::DefaultRead));
    CHECK(!om::rptr::regionCmdIsRead(RegionCmd::Save));
    CHECK(om::rptr::regionCmdIsFlood(RegionCmd::AllowFlood));
    CHECK(om::rptr::regionCmdIsFlood(RegionCmd::DenyFlood));
    CHECK(!om::rptr::regionCmdIsFlood(RegionCmd::DefaultSet));
    // A change's answer: allowf/denyf/save only "OK"; a default change only the "now" sentence.
    CHECK(om::rptr::regionChangeAnswerOk(RegionCmd::AllowFlood, "OK"));
    CHECK(om::rptr::regionChangeAnswerOk(RegionCmd::DenyFlood, "OK"));
    CHECK(om::rptr::regionChangeAnswerOk(RegionCmd::Save, "OK"));
    CHECK(!om::rptr::regionChangeAnswerOk(RegionCmd::AllowFlood, "Err - unknown region"));
    CHECK(!om::rptr::regionChangeAnswerOk(RegionCmd::Save, "Err - save failed"));
    CHECK(om::rptr::regionChangeAnswerOk(RegionCmd::DefaultSet, " default scope is now si"));
    CHECK(om::rptr::regionChangeAnswerOk(RegionCmd::DefaultClear, " default scope is now <null>"));
    CHECK(!om::rptr::regionChangeAnswerOk(RegionCmd::DefaultSet, "Err - region table full"));
    CHECK(!om::rptr::regionChangeAnswerOk(RegionCmd::DefaultSet, " default scope is si"));

    CHECK(om::rptr::cliRegionAllow(line, sizeof(line), "si") > 0);
    CHECK_STR(line, "region allowf si");
    CHECK(om::rptr::cliRegionDeny(line, sizeof(line), "si") > 0);
    CHECK_STR(line, "region denyf si");
    CHECK(om::rptr::cliRegionDefault(line, sizeof(line), true, "si") > 0);
    CHECK_STR(line, "region default si");
    CHECK(om::rptr::cliRegionDefault(line, sizeof(line), false, nullptr) > 0);
    CHECK_STR(line, "region default <null>");
    // A name that is not RegionMap's alphabet, the wildcard, an empty name or >30 bytes is refused.
    CHECK_EQ(om::rptr::cliRegionAllow(line, sizeof(line), "*"), 0);
    CHECK_STR(line, "");
    CHECK_EQ(om::rptr::cliRegionAllow(line, sizeof(line), "a b"), 0);
    CHECK_EQ(om::rptr::cliRegionDeny(line, sizeof(line), ""), 0);
    char too_long[40];
    memset(too_long, 'a', 31);
    too_long[31] = '\0';
    CHECK_EQ(om::rptr::cliRegionDefault(line, sizeof(line), true, too_long), 0);

    // --- the normal lists: names without '#', '*' first, flood state from the list it is in ---------
    Settings st;
    CHECK(om::rptr::settingsApplyRead(&st, om::rptr::kCliRegionListAllowed, "b,a"));
    CHECK(om::rptr::settingsApplyRead(&st, om::rptr::kCliRegionListDenied, "c"));
    CHECK(om::rptr::settingsApplyRead(&st, om::rptr::kCliRegionDefaultRead, " default scope is b"));
    CHECK_EQ(st.regions.count, 3);
    CHECK_EQ(st.regions.more, 0);
    CHECK(!st.regions.incomplete);
    CHECK_STR(st.regions.rows[0].name, "b");
    CHECK(st.regions.rows[0].floodOn);
    CHECK(!st.regions.rows[0].wildcard);
    CHECK_STR(st.regions.rows[1].name, "a");
    CHECK(st.regions.rows[1].floodOn);
    CHECK_STR(st.regions.rows[2].name, "c");
    CHECK(!st.regions.rows[2].floodOn);
    CHECK(st.regions.defaultKnown);
    CHECK(st.regions.hasDefault);
    CHECK_STR(st.regions.defaultName, "b");
    CHECK(!st.regions.unsaved);
    CHECK(om::rptr::settingsRowValue(st, (int)SetRow::RegionDefault, line, sizeof(line)));
    CHECK_STR(line, "#b");
    CHECK(om::rptr::settingsRowValue(st, (int)SetRow::RegionFirst, line, sizeof(line)));
    CHECK_STR(line, "flood on");
    CHECK(om::rptr::settingsRowValue(st, (int)SetRow::RegionFirst + 2, line, sizeof(line)));
    CHECK_STR(line, "flood off");
    CHECK(om::rptr::settingsRowValue(st, (int)SetRow::RegionsHeading, line, sizeof(line)));
    CHECK_STR(line, "3 regions");
    st.regions.unsaved = true;
    CHECK(om::rptr::settingsRowValue(st, (int)SetRow::RegionsHeading, line, sizeof(line)));
    CHECK_STR(line, "Unsaved changes");
    CHECK(om::rptr::settingsRowValue(st, (int)SetRow::SaveRegions, line, sizeof(line)));
    CHECK_STR(line, "save now");

    // --- '*' is the first row, read-only, and can never be a default or a toggle command -------------
    Settings wild;
    CHECK(om::rptr::settingsApplyRead(&wild, om::rptr::kCliRegionListAllowed, "*,rt"));
    CHECK(om::rptr::settingsApplyRead(&wild, om::rptr::kCliRegionListDenied, "x"));
    CHECK_EQ(wild.regions.count, 3);
    CHECK(wild.regions.rows[0].wildcard);
    CHECK(wild.regions.rows[0].floodOn);
    CHECK_STR(om::rptr::regionRowLabel(wild.regions.rows[0], line, sizeof(line)), "* all other traffic");
    CHECK_STR(om::rptr::regionRowLabel(wild.regions.rows[1], line, sizeof(line)), "#rt");
    CHECK_EQ(om::rptr::cliRegionToggle(line, sizeof(line), wild.regions.rows[0]), 0);
    CHECK_STR(line, "");
    CHECK(om::rptr::cliRegionToggle(line, sizeof(line), wild.regions.rows[1]) > 0);   // flood on -> deny
    CHECK_STR(line, "region denyf rt");
    CHECK(om::rptr::cliRegionToggle(line, sizeof(line), wild.regions.rows[2]) > 0);   // flood off -> allow
    CHECK_STR(line, "region allowf x");
    CHECK_EQ(om::rptr::regionSelectableCount(wild.regions), 2);   // never the wildcard
    const char* nm = nullptr;
    CHECK(om::rptr::regionSelectableName(wild.regions, 0, &nm));
    CHECK_STR(nm, "rt");
    CHECK(om::rptr::regionSelectableName(wild.regions, 1, &nm));
    CHECK_STR(nm, "x");
    CHECK(!om::rptr::regionSelectableName(wild.regions, 2, &nm));
    CHECK_EQ(om::rptr::cliRegionDefaultPick(line, sizeof(line), wild.regions, 0), (int)strlen("region default rt"));
    CHECK_STR(line, "region default rt");
    CHECK_EQ(om::rptr::cliRegionDefaultPick(line, sizeof(line), wild.regions, 2), (int)strlen("region default <null>"));
    CHECK_STR(line, "region default <null>");
    CHECK_EQ(om::rptr::cliRegionDefaultPick(line, sizeof(line), wild.regions, 3), 0);   // only parsed names/null
    CHECK_STR(line, "");

    // --- "-none-", a trailing comma and empty items ------------------------------------------------
    Settings none;
    CHECK(om::rptr::settingsApplyRead(&none, om::rptr::kCliRegionListAllowed, "-none-"));
    CHECK(om::rptr::settingsApplyRead(&none, om::rptr::kCliRegionListDenied, "-none-"));
    CHECK(om::rptr::settingsApplyRead(&none, om::rptr::kCliRegionDefaultRead, " default scope is <null>"));
    CHECK_EQ(none.regions.count, 0);
    CHECK(none.regions.defaultKnown);
    CHECK(!none.regions.hasDefault);
    CHECK(om::rptr::settingsRowValue(none, (int)SetRow::RegionDefault, line, sizeof(line)));
    CHECK_STR(line, "<null>");

    Settings commas;
    CHECK(om::rptr::settingsApplyRead(&commas, om::rptr::kCliRegionListAllowed, "a,,b,"));
    CHECK(om::rptr::settingsApplyRead(&commas, om::rptr::kCliRegionListDenied, ",c,"));
    CHECK_EQ(commas.regions.count, 3);
    CHECK_STR(commas.regions.rows[0].name, "a");
    CHECK_STR(commas.regions.rows[1].name, "b");
    CHECK_STR(commas.regions.rows[2].name, "c");
    CHECK(commas.regions.rows[0].floodOn);
    CHECK(!commas.regions.rows[2].floodOn);

    // --- an unparseable list and a name in BOTH lists: the raw answer, no guessed row ----------------
    Settings bad;
    CHECK(!om::rptr::settingsApplyRead(&bad, om::rptr::kCliRegionListAllowed,
                                       "Err - use 'allowed' or 'denied'"));
    CHECK_EQ(bad.regions.count, 0);
    CHECK(bad.regions.noteBad);
    CHECK_STR(bad.regions.note, "Err - use 'allowed' or 'denied'");

    Settings dup;
    CHECK(om::rptr::settingsApplyRead(&dup, om::rptr::kCliRegionListAllowed, "a,b"));
    CHECK(!om::rptr::settingsApplyRead(&dup, om::rptr::kCliRegionListDenied, "b,c"));
    CHECK_EQ(dup.regions.count, 0);
    CHECK(dup.regions.noteBad);
    CHECK_STR(dup.regions.note, "a,b");
    CHECK(om::rptr::settingsRowValue(dup, (int)SetRow::RegionsHeading, line, sizeof(line)));
    CHECK_STR(line, "a,b");

    // --- the "may be incomplete" flag uses RegionMap.cpp:337's own fit test --------------------------
    char list127[160];
    int  p = 0;
    for (int i = 0; i < 63; ++i) { list127[p++] = 'a'; list127[p++] = ','; }
    list127[p++] = 'a';
    list127[p]   = '\0';
    CHECK_EQ((int)strlen(list127), 127);
    Settings fits;
    CHECK(om::rptr::settingsApplyRead(&fits, om::rptr::kCliRegionListAllowed, list127));
    CHECK(om::rptr::settingsApplyRead(&fits, om::rptr::kCliRegionListDenied, "-none-"));
    CHECK(!fits.regions.incomplete);
    CHECK(om::rptr::settingsRowValue(fits, (int)SetRow::RegionsHeading, line, sizeof(line)));
    CHECK_STR(line, "1 region");   // the repeated 'a' is one name

    char list128[160];
    p = 0;
    for (int i = 0; i < 63; ++i) { list128[p++] = 'a'; list128[p++] = ','; }
    list128[p++] = 'a';
    list128[p++] = 'a';
    list128[p]   = '\0';
    CHECK_EQ((int)strlen(list128), 128);
    Settings full;
    CHECK(om::rptr::settingsApplyRead(&full, om::rptr::kCliRegionListAllowed, list128));
    CHECK(om::rptr::settingsApplyRead(&full, om::rptr::kCliRegionListDenied, "-none-"));
    CHECK(full.regions.incomplete);
    CHECK(om::rptr::settingsRowValue(full, (int)SetRow::RegionsHeading, line, sizeof(line)));
    CHECK_STR(line, "List may be incomplete (the repeater's reply is full)");

    // --- the row cap: 8 rows, then "+N more" --------------------------------------------------------
    char many[256];
    p = 0;
    for (int i = 0; i < 12; ++i) p += snprintf(many + p, sizeof(many) - (size_t)p, i == 0 ? "r%d" : ",r%d", i);
    Settings cap;
    CHECK(om::rptr::settingsApplyRead(&cap, om::rptr::kCliRegionListAllowed, many));
    CHECK(om::rptr::settingsApplyRead(&cap, om::rptr::kCliRegionListDenied, "-none-"));
    CHECK_EQ(om::rptr::kMaxRegionRows, 8);
    CHECK_EQ(cap.regions.count, 8);
    CHECK_EQ(cap.regions.more, 4);
    CHECK_STR(cap.regions.rows[7].name, "r7");
    CHECK(om::rptr::settingsRowValue(cap, (int)SetRow::RegionsHeading, line, sizeof(line)));
    CHECK_STR(line, "12 regions \xc2\xb7 +4 more");

    // --- the list arithmetic: hidden region slots are skipped, Add and Save follow the parsed count ----
    CHECK_EQ(om::rptr::settingsRowCount(cap), (int)SetRow::RegionFirst + 8 + 2);
    CHECK_EQ(om::rptr::settingsListIndex(cap, (int)SetRow::AddRegion), (int)SetRow::RegionFirst + 8);
    CHECK_EQ(om::rptr::settingsListIndex(cap, (int)SetRow::SaveRegions), (int)SetRow::RegionFirst + 8 + 1);
    CHECK_EQ(om::rptr::settingsRowAtIndex(cap, (int)SetRow::RegionFirst + 8), (int)SetRow::AddRegion);
    CHECK_EQ(om::rptr::settingsRowAtIndex(cap, (int)SetRow::RegionFirst + 9), (int)SetRow::SaveRegions);
    CHECK_EQ(om::rptr::settingsListIndex(cap, (int)SetRow::RegionFirst + 7), (int)SetRow::RegionFirst + 7);
    CHECK_EQ(om::rptr::settingsRowStep(cap, (int)SetRow::SaveRegions, -1), (int)SetRow::AddRegion);
    CHECK_EQ(om::rptr::settingsRowStep(cap, (int)SetRow::RegionFirst, -1), (int)SetRow::RegionHome);
    // S529 round J (the info page's "dn settings" hint): Down from the INFO page (row -1) enters the first
    // SETTINGS row, and Up from that row returns to the info page. ARMED got/want: Down got 0 / want 0;
    // Up from the info page got -1 / want -1 (it does not move, which is why the hint names "dn", not "up").
    CHECK_EQ(om::rptr::settingsRowStep(cap, -1, -1), -1);
    CHECK_EQ(om::rptr::settingsRowStep(cap, -1, 1), 0);
    CHECK_EQ(om::rptr::settingsRowStep(cap, 0, -1), -1);   // the first row's "↑ info" really goes back
    Settings empty;
    CHECK(om::rptr::settingsApplyRead(&empty, om::rptr::kCliRegionListAllowed, "-none-"));
    CHECK(om::rptr::settingsApplyRead(&empty, om::rptr::kCliRegionListDenied, "-none-"));
    CHECK_EQ(om::rptr::settingsRowCount(empty), (int)SetRow::RegionFirst + 2);
    CHECK_EQ(om::rptr::settingsRowStep(empty, (int)SetRow::RegionDefault, 1), (int)SetRow::RegionHome);
    CHECK_EQ(om::rptr::settingsRowStep(empty, (int)SetRow::RegionHome, 1), (int)SetRow::AddRegion);
    CHECK_EQ(om::rptr::settingsRowStep(empty, (int)SetRow::SaveRegions, -1), (int)SetRow::AddRegion);

    // --- the default answer's exact prefix: the READ form, never the SET form ------------------------
    Settings def;
    CHECK(om::rptr::settingsApplyRead(&def, om::rptr::kCliRegionDefaultRead, " default scope is si"));
    CHECK(def.regions.defaultKnown);
    CHECK(def.regions.hasDefault);
    CHECK_STR(def.regions.defaultName, "si");
    CHECK(!def.regions.defaultBad);
    Settings defnull;
    CHECK(om::rptr::settingsApplyRead(&defnull, om::rptr::kCliRegionDefaultRead, " default scope is <null>"));
    CHECK(defnull.regions.defaultKnown);
    CHECK(!defnull.regions.hasDefault);
    Settings defbad;
    CHECK(!om::rptr::settingsApplyRead(&defbad, om::rptr::kCliRegionDefaultRead, " default scope is now si"));
    CHECK(defbad.regions.defaultBad);
    CHECK_STR(defbad.regions.defaultRaw, " default scope is now si");
    CHECK(om::rptr::settingsRowValue(defbad, (int)SetRow::RegionDefault, line, sizeof(line)));
    CHECK_STR(line, " default scope is now si");

    // --- the confirm sentences, exact ---------------------------------------------------------------
    CHECK(om::rptr::confirmRegionFloodText(line, sizeof(line), "si", true) > 0);
    CHECK_STR(line,
              "Stop repeating floods scoped to #si? Takes effect now, kept after a reboot only after Save regions.");
    CHECK(om::rptr::confirmRegionFloodText(line, sizeof(line), "si", false) > 0);
    CHECK_STR(line,
              "Repeat floods scoped to #si again? Takes effect now, kept after a reboot only after Save regions.");
    CHECK(om::rptr::confirmRegionDefaultText(line, sizeof(line), true, "si") > 0);
    CHECK_STR(line, "Make #si the default scope? The repeater saves this at once.");
    CHECK(om::rptr::confirmRegionDefaultText(line, sizeof(line), false, nullptr) > 0);
    CHECK_STR(line, "Clear the default scope? The repeater saves this at once.");
    CHECK_STR(om::rptr::kRegionSaveQuestion, "Save the region settings on the repeater?");

    // --- the rows exist in the list, in the required order ------------------------------------------
    CHECK_STR(om::rptr::setRowLabel((int)SetRow::RegionsHeading), "REGIONS");
    CHECK_STR(om::rptr::setRowLabel((int)SetRow::RegionDefault), "Default region");
    CHECK_STR(om::rptr::setRowLabel((int)SetRow::SaveRegions), "Save regions");
    CHECK(om::rptr::setRowIsRegionHeading((int)SetRow::RegionsHeading));
    CHECK(om::rptr::setRowIsRegionDefault((int)SetRow::RegionDefault));
    CHECK(om::rptr::setRowIsRegionSave((int)SetRow::SaveRegions));
    CHECK(om::rptr::setRowIsRegionSlot((int)SetRow::RegionFirst));
    CHECK(om::rptr::setRowIsRegionSlot((int)SetRow::RegionLast));
    CHECK(!om::rptr::setRowIsRegionSlot((int)SetRow::SaveRegions));
    CHECK((int)SetRow::RegionsHeading > (int)SetRow::Dutycycle);

    // ================================================================================= S528 v116 round E
    // --- the tree parser: depth, home, F flag, wildcard first, and the lists as the flood truth --------
    Settings tree;
    CHECK(om::rptr::settingsApplyRead(&tree, om::rptr::kCliRegionListAllowed, "*,a,d"));
    CHECK(om::rptr::settingsApplyRead(&tree, om::rptr::kCliRegionListDenied, "b,c"));
    CHECK(om::rptr::settingsApplyRead(&tree, om::rptr::kCliRegionTree,
                                      "* F\n a F\n  b^ F\n   c F\n  d F\n"));
    CHECK(tree.regions.haveTree);
    CHECK(!tree.regions.treeBad);
    CHECK(!tree.regions.treeIncomplete);
    CHECK_EQ(tree.regions.treeCount, 5);
    CHECK_EQ(tree.regions.count, 5);   // wildcard + a,d (allowed) + b,c (denied)
    CHECK_STR(tree.regions.tree[0].name, "*");
    CHECK_EQ(tree.regions.tree[0].depth, 0);
    CHECK(tree.regions.tree[0].wildcard);
    CHECK(tree.regions.tree[0].floodOn);
    CHECK_STR(tree.regions.tree[1].name, "a");
    CHECK_EQ(tree.regions.tree[1].depth, 1);
    CHECK_STR(tree.regions.tree[1].parent, "*");
    CHECK_STR(tree.regions.tree[2].name, "b");
    CHECK_EQ(tree.regions.tree[2].depth, 2);
    CHECK(tree.regions.tree[2].home);
    CHECK_STR(tree.regions.tree[2].parent, "a");
    CHECK_EQ(tree.regions.tree[3].depth, 3);
    CHECK_STR(tree.regions.tree[3].parent, "b");
    CHECK(tree.regions.tree[3].floodOn);          // the tree says F ...
    CHECK(tree.regions.homeKnown);
    CHECK(tree.regions.hasHome);
    CHECK_STR(tree.regions.homeName, "b");
    auto rowNamed = [&](const char* n) -> const om::rptr::RegionRow* {
        for (int i = 0; i < tree.regions.count; ++i) {
            if (!tree.regions.rows[i].wildcard && strcmp(tree.regions.rows[i].name, n) == 0)
                return &tree.regions.rows[i];
        }
        return nullptr;
    };
    CHECK(rowNamed("a") != nullptr);
    CHECK_EQ(rowNamed("a")->depth, 1);
    CHECK_EQ(rowNamed("c")->depth, 3);
    CHECK(!rowNamed("c")->floodOn);               // ... but the LIST is the flood truth
    CHECK(rowNamed("b")->home);
    CHECK_STR(rowNamed("b")->parent, "a");
    CHECK_STR(om::rptr::regionRowLabel(*rowNamed("a"), line, sizeof(line)), "  #a");
    CHECK_STR(om::rptr::regionRowLabel(*rowNamed("b"), line, sizeof(line)), "    #b \xc2\xb7 home");
    CHECK_STR(om::rptr::regionRowLabel(*rowNamed("c"), line, sizeof(line)), "      #c");
    CHECK(om::rptr::settingsRowValue(tree, (int)SetRow::RegionHome, line, sizeof(line)));
    CHECK_STR(line, "#b");
    CHECK_STR(om::rptr::setRowLabel((int)SetRow::RegionHome), "Home region");
    CHECK_STR(om::rptr::setRowLabel((int)SetRow::AddRegion), "Add region");

    // The tree must agree with the lists about WHICH names exist; otherwise the raw tree is the note and
    // no row is guessed (round C's note path).
    Settings disagree;
    CHECK(om::rptr::settingsApplyRead(&disagree, om::rptr::kCliRegionListAllowed, "*,a"));
    CHECK(om::rptr::settingsApplyRead(&disagree, om::rptr::kCliRegionListDenied, "-none-"));
    CHECK(!om::rptr::settingsApplyRead(&disagree, om::rptr::kCliRegionTree, "* F\n a F\n  ghost F\n"));
    CHECK_EQ(disagree.regions.count, 0);
    CHECK(disagree.regions.treeBad);
    CHECK(disagree.regions.noteBad);
    CHECK_STR(disagree.regions.note, "* F\n a F\n  ghost F\n");

    // S528 round F (F6): a CUT tree (no final newline, as BufStream leaves it) whose complete lines parse
    // is no longer the raw-note path: both lists parsed, so their rows are kept, with no nesting and no home,
    // and the heading says the list may be incomplete. Add and Move stay off (v116's rule).
    Settings cut;
    CHECK(om::rptr::settingsApplyRead(&cut, om::rptr::kCliRegionListAllowed, "*,a"));
    CHECK(om::rptr::settingsApplyRead(&cut, om::rptr::kCliRegionListDenied, "-none-"));
    CHECK(om::rptr::settingsApplyRead(&cut, om::rptr::kCliRegionTree, "* F\n a"));
    CHECK(cut.regions.treeIncomplete);
    CHECK(cut.regions.incomplete);
    CHECK(!cut.regions.treeBad);
    CHECK(!cut.regions.noteBad);
    CHECK_STR(cut.regions.note, "");
    CHECK(!cut.regions.homeKnown);      // the partial tree is dropped: no home guessed
    CHECK_EQ(cut.regions.treeCount, 0);
    CHECK_EQ(cut.regions.count, 2);     // wildcard + a, from the lists
    CHECK_EQ(cut.regions.rows[1].depth, 0);
    CHECK(!cut.regions.rows[1].home);
    CHECK(om::rptr::settingsRowValue(cut, (int)SetRow::RegionsHeading, line, sizeof(line)));
    CHECK_STR(line, "List may be incomplete (the repeater's reply is full)");
    {
        char why[96];
        CHECK(om::rptr::regionAddCheck(cut.regions, "zz", why, sizeof(why)) ==
              om::rptr::RegionAddCheck::Cut);
    }

    // A cut tree with a MALFORMED complete line is still the raw-note path (the cut does not excuse it).
    Settings cutbad;
    CHECK(om::rptr::settingsApplyRead(&cutbad, om::rptr::kCliRegionListAllowed, "*,a"));
    CHECK(om::rptr::settingsApplyRead(&cutbad, om::rptr::kCliRegionListDenied, "-none-"));
    CHECK(!om::rptr::settingsApplyRead(&cutbad, om::rptr::kCliRegionTree, "* F\n  \n a"));
    CHECK(cutbad.regions.treeBad);
    CHECK(cutbad.regions.noteBad);
    CHECK_STR(cutbad.regions.note, "* F\n  \n a");
    CHECK_EQ(cutbad.regions.count, 0);

    // S528 round F (F4): a COMPLETE tree longer than the old 95-byte threshold is not "full". Four 29-byte
    // names at growing depth make a 142-byte tree that ends in a newline; BufStream would have written all of
    // it. The old "+ one maximum line" test called this cut.
    {
        char nam[4][30];
        for (int i = 0; i < 4; ++i) {
            memset(nam[i], 'A' + i, 29);
            nam[i][29] = '\0';
        }
        char raw[700];
        int  p = 0;
        p += snprintf(raw + p, sizeof(raw) - (size_t)p, "* F\n");
        for (int i = 0; i < 4; ++i)
            p += snprintf(raw + p, sizeof(raw) - (size_t)p, "%*s%s F\n", i + 1, "", nam[i]);
        char allowed[160];
        int  q = 0;
        q += snprintf(allowed + q, sizeof(allowed) - (size_t)q, "*,");
        for (int i = 0; i < 4; ++i)
            q += snprintf(allowed + q, sizeof(allowed) - (size_t)q, i == 0 ? "%s" : ",%s", nam[i]);
        CHECK_EQ((int)strlen(raw), 142);
        Settings big;
        CHECK(om::rptr::settingsApplyRead(&big, om::rptr::kCliRegionListAllowed, allowed));
        CHECK(om::rptr::settingsApplyRead(&big, om::rptr::kCliRegionListDenied, "-none-"));
        CHECK(om::rptr::settingsApplyRead(&big, om::rptr::kCliRegionTree, raw));
        CHECK(!big.regions.treeBad);
        CHECK(!big.regions.treeIncomplete);   // 142 of 159 bytes
        CHECK(!big.regions.incomplete);
        CHECK_EQ(big.regions.treeCount, 5);
        CHECK(om::rptr::settingsRowValue(big, (int)SetRow::RegionsHeading, line, sizeof(line)));
        CHECK_STR(line, "5 regions");
    }

    // --- ADD checks: every refusal names its reason; none sends anything ------------------------------
    {
        char why[96];
        CHECK(om::rptr::regionAddCheck(tree.regions, "", why, sizeof(why)) ==
              om::rptr::RegionAddCheck::Empty);
        CHECK_STR(why, "Type a name first");
        CHECK(om::rptr::regionAddCheck(tree.regions, "a b", why, sizeof(why)) ==
              om::rptr::RegionAddCheck::BadChar);
        char too_long[40];
        memset(too_long, 'a', 30);
        too_long[30] = '\0';
        CHECK(om::rptr::regionAddCheck(tree.regions, too_long, why, sizeof(why)) ==
              om::rptr::RegionAddCheck::TooLong);
        CHECK(strstr(why, "29") != nullptr);
        CHECK(om::rptr::regionAddCheck(tree.regions, "$private", why, sizeof(why)) ==
              om::rptr::RegionAddCheck::Private);
        CHECK_STR(why, "Private regions need keys on the repeater; not supported here");
        CHECK(om::rptr::regionAddCheck(tree.regions, "a", why, sizeof(why)) ==
              om::rptr::RegionAddCheck::Exists);
        CHECK_STR(why, "#a already exists: use Move to…");
        CHECK(om::rptr::regionAddCheck(tree.regions, "#a", why, sizeof(why)) ==
              om::rptr::RegionAddCheck::Exists);   // '#' ignored, exactly like findByName
        CHECK(om::rptr::regionAddCheck(tree.regions, "A", why, sizeof(why)) ==
              om::rptr::RegionAddCheck::Ok);       // strcmp: case-sensitive, so "A" is new
        Settings no_tree;
        CHECK(om::rptr::regionAddCheck(no_tree.regions, "x", why, sizeof(why)) ==
              om::rptr::RegionAddCheck::NotRead);
    }
    // 32 named tree nodes = the table is full (MAX_REGION_ENTRIES, RegionMap.h:8). Counted as the tree's
    // non-wildcard lines; that is the only count the page can see.
    {
        char raw[700];
        char allowed[256];
        int  p = snprintf(raw, sizeof(raw), "*\n");
        int  q = snprintf(allowed, sizeof(allowed), "*,");
        for (int i = 0; i < 32; ++i) {
            char nm[2];
            nm[0] = i < 26 ? (char)('A' + i) : (char)('0' + (i - 26));
            nm[1] = '\0';
            // No " F": the flag is optional (RegionMap.cpp:296-303), and 32 flagged lines would not fit
            // in the repeater's own 160-byte reply anyway.
            p += snprintf(raw + p, sizeof(raw) - (size_t)p, " %s\n", nm);
            q += snprintf(allowed + q, sizeof(allowed) - (size_t)q, "%s%s", i == 0 ? "" : ",", nm);
        }
        Settings full;
        CHECK(om::rptr::settingsApplyRead(&full, om::rptr::kCliRegionListAllowed, allowed));
        CHECK(om::rptr::settingsApplyRead(&full, om::rptr::kCliRegionListDenied, "-none-"));
        CHECK(om::rptr::settingsApplyRead(&full, om::rptr::kCliRegionTree, raw));
        CHECK_EQ(om::rptr::regionTreeNameCount(full.regions), 32);
        char why[96];
        CHECK(om::rptr::regionAddCheck(full.regions, "new", why, sizeof(why)) ==
              om::rptr::RegionAddCheck::Full);
        CHECK_STR(why, "The repeater's 32-region table is full");
    }

    // --- MOVE picker: top level + every name EXCEPT self and its whole subtree (3-level case) --------
    CHECK_EQ(om::rptr::regionParentPickCount(tree.regions, nullptr), 5);   // top + a,b,c,d (add)
    CHECK_EQ(om::rptr::regionParentPickCount(tree.regions, "b"), 3);       // excludes b and c
    const char* pn = nullptr;
    bool        ptop = false;
    CHECK(om::rptr::regionParentPickName(tree.regions, "b", 0, &pn, &ptop));
    CHECK(ptop);
    CHECK(om::rptr::regionParentPickName(tree.regions, "b", 1, &pn, &ptop));
    CHECK(!ptop);
    CHECK_STR(pn, "a");
    CHECK(om::rptr::regionParentPickName(tree.regions, "b", 2, &pn, &ptop));
    CHECK_STR(pn, "d");
    CHECK(!om::rptr::regionParentPickName(tree.regions, "b", 3, &pn, &ptop));
    CHECK_EQ(om::rptr::regionParentPickCount(tree.regions, "a"), 1);       // a,b,c,d are all its subtree
    // Claude S528 review: a CUT list refuses Add (a hidden name would be moved) and every Move pick (a hidden
    // descendant would make a loop); a complete one does not.
    {
        CHECK(om::rptr::regionTreeComplete(tree.regions));
        Settings cut = tree;
        cut.regions.incomplete = true;
        CHECK(!om::rptr::regionTreeComplete(cut.regions));
        char why[96];
        CHECK(om::rptr::regionAddCheck(cut.regions, "zz", why, sizeof(why)) == om::rptr::RegionAddCheck::Cut);
        CHECK(om::rptr::regionAddCheck(tree.regions, "zz", why, sizeof(why)) == om::rptr::RegionAddCheck::Ok);
        const char* cn = nullptr;
        bool        ctop = false;
        CHECK(!om::rptr::regionParentPickName(cut.regions, "b", 0, &cn, &ctop));
        CHECK(om::rptr::regionParentPickName(cut.regions, nullptr, 0, &cn, &ctop));   // the Add picker's read
    }
    CHECK(om::rptr::regionHasChildren(tree.regions, "a"));
    CHECK(om::rptr::regionHasChildren(tree.regions, "b"));
    CHECK(!om::rptr::regionHasChildren(tree.regions, "c"));
    CHECK(!om::rptr::regionHasChildren(tree.regions, "d"));

    // --- the round E command builders and their exact upstream answers --------------------------------
    CHECK_EQ(om::rptr::cliRegionPut(line, sizeof(line), "si", nullptr), (int)strlen("region put #si"));
    CHECK_STR(line, "region put #si");
    CHECK(om::rptr::cliRegionPut(line, sizeof(line), "#si", "a") > 0);
    CHECK_STR(line, "region put #si #a");
    CHECK(om::rptr::cliRegionPut(line, sizeof(line), "si", "*") > 0);
    CHECK_STR(line, "region put #si");
    CHECK(om::rptr::cliRegionRemove(line, sizeof(line), "b") > 0);
    CHECK_STR(line, "region remove b");
    CHECK(om::rptr::cliRegionHome(line, sizeof(line), "b") > 0);
    CHECK_STR(line, "region home b");
    CHECK_EQ((int)om::rptr::regionCmdKind("region"), (int)RegionCmd::TreeRead);
    CHECK_EQ((int)om::rptr::regionCmdKind("region put #si"), (int)RegionCmd::Put);
    CHECK_EQ((int)om::rptr::regionCmdKind("region remove b"), (int)RegionCmd::Remove);
    CHECK_EQ((int)om::rptr::regionCmdKind("region home b"), (int)RegionCmd::HomeSet);
    CHECK(om::rptr::regionChangeAnswerOk(RegionCmd::Put, "OK - (flood allowed)"));
    CHECK(!om::rptr::regionChangeAnswerOk(RegionCmd::Put, "OK"));
    CHECK(om::rptr::regionChangeAnswerOk(RegionCmd::Remove, "OK"));
    CHECK(om::rptr::regionChangeAnswerOk(RegionCmd::HomeSet, " home is now b"));
    CHECK(!om::rptr::regionChangeAnswerOk(RegionCmd::HomeSet, "Err - unknown region"));

    // Round E item 4: the denyf repair line exists ONLY for a region whose flood was OFF before the move.
    CHECK_EQ(om::rptr::cliRegionMoveSecond(line, sizeof(line), "b", false), (int)strlen("region denyf b"));
    CHECK_STR(line, "region denyf b");
    CHECK_EQ(om::rptr::cliRegionMoveSecond(line, sizeof(line), "b", true), 0);
    CHECK_STR(line, "");

    // --- item 7: no builder and no name can ever produce `region load` or `region def` ---------------
    strcpy(line, "region load");
    CHECK_EQ(om::rptr::regionLineGuard(line, sizeof(line), (int)strlen(line)), 0);
    CHECK_STR(line, "");
    strcpy(line, "region load x");
    CHECK_EQ(om::rptr::regionLineGuard(line, sizeof(line), (int)strlen(line)), 0);
    CHECK_STR(line, "");
    strcpy(line, "region def");
    CHECK_EQ(om::rptr::regionLineGuard(line, sizeof(line), (int)strlen(line)), 0);
    CHECK_STR(line, "");
    strcpy(line, "region def a F");
    CHECK_EQ(om::rptr::regionLineGuard(line, sizeof(line), (int)strlen(line)), 0);
    CHECK_STR(line, "");
    strcpy(line, "region allowf si");
    CHECK_EQ(om::rptr::regionLineGuard(line, sizeof(line), (int)strlen(line)), (int)strlen("region allowf si"));
    CHECK_STR(line, "region allowf si");
    CHECK(om::rptr::cliRegionRemove(line, sizeof(line), "load") > 0);
    CHECK_STR(line, "region remove load");
    CHECK(om::rptr::cliRegionPut(line, sizeof(line), "load", "def") > 0);
    CHECK_STR(line, "region put #load #def");

    // --- the round E confirm sentences, exact ---------------------------------------------------------
    CHECK(om::rptr::confirmRegionAddText(line, sizeof(line), "si", "a") > 0);
    CHECK_STR(line, "Add #si under #a? New regions start with flood ON (the repeater's rule).");
    CHECK(om::rptr::confirmRegionAddText(line, sizeof(line), "si", nullptr) > 0);
    CHECK_STR(line, "Add #si at top level? New regions start with flood ON (the repeater's rule).");
    CHECK(om::rptr::confirmRegionMoveText(line, sizeof(line), "si", "a", true) > 0);
    CHECK_STR(line, "Move #si to #a? A move turns flood ON (it already is).");
    CHECK(om::rptr::confirmRegionMoveText(line, sizeof(line), "si", "a", false) > 0);
    CHECK_STR(line, "Move #si to #a? A move turns flood ON, so it is set back off right after (it is off now).");
    CHECK(om::rptr::confirmRegionRemoveText(line, sizeof(line), "si", true, true) > 0);
    CHECK(strstr(line, "Remove #si?") != nullptr);
    CHECK(strstr(line, "default scope") != nullptr);
    CHECK(strstr(line, "home region") != nullptr);
    CHECK(om::rptr::confirmRegionHomeText(line, sizeof(line), "si", false) > 0);
    CHECK_STR(line, "Make #si the home region? RAM only until Save regions.");

    // ================================================================================= S528 v117 round F
    // --- F1: a 53-node tree (158 bytes, a legal flat depth-1 chain) must be REFUSED, never written past
    // tree[33]. The ASan stage of this suite is the memory proof; treeCount pins the refusal in -O2 too.
    {
        char raw[400];
        int  p = snprintf(raw, sizeof(raw), "*\n");
        for (int i = 0; i < 52; ++i) {
            const char nm = i < 26 ? (char)('A' + i) : (char)('a' + (i - 26));
            p += snprintf(raw + p, sizeof(raw) - (size_t)p, " %c\n", nm);
        }
        CHECK_EQ(p, 158);
        Settings many;
        CHECK(om::rptr::settingsApplyRead(&many, om::rptr::kCliRegionListAllowed, "*,A"));
        CHECK(om::rptr::settingsApplyRead(&many, om::rptr::kCliRegionListDenied, "-none-"));
        CHECK(!om::rptr::settingsApplyRead(&many, om::rptr::kCliRegionTree, raw));
        CHECK(many.regions.treeBad);
        CHECK(!many.regions.treeIncomplete);   // 158 bytes, ends in a newline: not the F4 cut case
        CHECK(many.regions.noteBad);
        CHECK_STR(many.regions.note, raw);
        CHECK_EQ(many.regions.count, 0);
        CHECK(many.regions.treeCount <= om::rptr::kMaxRegionTreeNodes);
    }

    // --- F4: a COMPLETE 112-byte 12-region tree is not "full" and not cut; the rows and the ordinary heading
    // are shown. (The sweep measured this at 112 bytes with 12 regions.)
    {
        char raw[400];
        char allowed[200];
        int  p = snprintf(raw, sizeof(raw), "*\n");
        int  q = snprintf(allowed, sizeof(allowed), "*");
        for (int i = 0; i < 12; ++i) {
            p += snprintf(raw + p, sizeof(raw) - (size_t)p, " rgn%03d%s\n", i, i < 7 ? " F" : "");
            q += snprintf(allowed + q, sizeof(allowed) - (size_t)q, ",rgn%03d", i);
        }
        CHECK_EQ((int)strlen(raw), 112);
        Settings complete;
        CHECK(om::rptr::settingsApplyRead(&complete, om::rptr::kCliRegionListAllowed, allowed));
        CHECK(om::rptr::settingsApplyRead(&complete, om::rptr::kCliRegionListDenied, "-none-"));
        CHECK(om::rptr::settingsApplyRead(&complete, om::rptr::kCliRegionTree, raw));
        CHECK(!complete.regions.treeBad);
        CHECK(!complete.regions.treeIncomplete);
        CHECK(!complete.regions.incomplete);
        CHECK_EQ(complete.regions.treeCount, 13);
        CHECK_EQ(complete.regions.count, 8);
        CHECK_EQ(complete.regions.more, 5);
        CHECK(om::rptr::settingsRowValue(complete, (int)SetRow::RegionsHeading, line, sizeof(line)));
        CHECK_STR(line, "13 regions · +5 more");
    }

    // --- G4(b): a 159-byte tree that ENDS IN '\n' and whose names equal the two complete lists' names is
    // provably complete (the missing tail held no name), so its nesting is used. The same payload with one
    // name missing from the lists keeps v117's conservative answer: cut, rows from the lists only.
    {
        char raw[400];
        char allowed[200];
        int  p = snprintf(raw, sizeof(raw), "*\n");
        int  q = snprintf(allowed, sizeof(allowed), "*");
        for (int i = 0; i < 19; ++i) {
            p += snprintf(raw + p, sizeof(raw) - (size_t)p, " rgn%02d%s\n", i, i < 12 ? " F" : "");
            q += snprintf(allowed + q, sizeof(allowed) - (size_t)q, ",rgn%02d", i);
        }
        CHECK_EQ((int)strlen(raw), 159);
        CHECK_EQ((int)strlen(allowed), 115);
        CHECK_EQ(raw[158], '\n');
        Settings full;
        CHECK(om::rptr::settingsApplyRead(&full, om::rptr::kCliRegionListAllowed, allowed));
        CHECK(om::rptr::settingsApplyRead(&full, om::rptr::kCliRegionListDenied, "-none-"));
        CHECK(om::rptr::settingsApplyRead(&full, om::rptr::kCliRegionTree, raw));
        CHECK(!full.regions.treeIncomplete);   // G4(b): provably complete
        CHECK(!full.regions.incomplete);
        CHECK(!full.regions.treeBad);
        CHECK(!full.regions.noteBad);
        CHECK_EQ(full.regions.treeCount, 20);
        CHECK_EQ(full.regions.count, 8);
        CHECK_EQ(full.regions.more, 12);
        CHECK(full.regions.homeKnown);
        CHECK_EQ(full.regions.rows[1].depth, 1);   // the nesting is used, not dropped
        CHECK(om::rptr::regionTreeComplete(full.regions));
        CHECK(om::rptr::settingsRowValue(full, (int)SetRow::RegionsHeading, line, sizeof(line)));
        CHECK_STR(line, "20 regions · +12 more");

        // One name in the tree is NOT in the lists: the tail could have held something, so it stays cut.
        char allowed_short[200];
        snprintf(allowed_short, sizeof(allowed_short), "%s", allowed);
        char* last = strrchr(allowed_short, ',');
        CHECK(last != nullptr);
        *last = '\0';   // drop ",rgn18"
        Settings differ;
        CHECK(om::rptr::settingsApplyRead(&differ, om::rptr::kCliRegionListAllowed, allowed_short));
        CHECK(om::rptr::settingsApplyRead(&differ, om::rptr::kCliRegionListDenied, "-none-"));
        CHECK(om::rptr::settingsApplyRead(&differ, om::rptr::kCliRegionTree, raw));
        CHECK(differ.regions.treeIncomplete);
        CHECK(differ.regions.incomplete);
        CHECK_EQ(differ.regions.treeCount, 0);   // not used for depth/home
        CHECK_EQ(differ.regions.count, 8);
        CHECK(!differ.regions.treeBad);
    }

    // --- G4(a): a trailing '^' is the home mark unless the lists say the '^' is part of the name. The lists
    // are the authority only when BOTH are present and neither is cut; otherwise v117's rule stands.
    {
        Settings n1;   // 'x^' NOT home
        CHECK(om::rptr::settingsApplyRead(&n1, om::rptr::kCliRegionListAllowed, "*,x^"));
        CHECK(om::rptr::settingsApplyRead(&n1, om::rptr::kCliRegionListDenied, "-none-"));
        CHECK(om::rptr::settingsApplyRead(&n1, om::rptr::kCliRegionTree, "*\n x^ F\n"));
        CHECK(!n1.regions.treeBad);
        CHECK_STR(n1.regions.tree[1].name, "x^");
        CHECK(!n1.regions.tree[1].home);
        CHECK(!n1.regions.hasHome);
        CHECK(om::rptr::regionTreeComplete(n1.regions));

        Settings h1;   // 'x' HOME ('x^' printed; the '^' is the mark, not part of the name)
        CHECK(om::rptr::settingsApplyRead(&h1, om::rptr::kCliRegionListAllowed, "*,x"));
        CHECK(om::rptr::settingsApplyRead(&h1, om::rptr::kCliRegionListDenied, "-none-"));
        CHECK(om::rptr::settingsApplyRead(&h1, om::rptr::kCliRegionTree, "*\n x^ F\n"));
        CHECK(!h1.regions.treeBad);
        CHECK_STR(h1.regions.tree[1].name, "x");
        CHECK(h1.regions.tree[1].home);
        CHECK_STR(h1.regions.homeName, "x");

        Settings cx;   // a region NAMED 'x^' that IS home: "x^^", the lists say x^
        CHECK(om::rptr::settingsApplyRead(&cx, om::rptr::kCliRegionListAllowed, "*,x^"));
        CHECK(om::rptr::settingsApplyRead(&cx, om::rptr::kCliRegionListDenied, "-none-"));
        CHECK(om::rptr::settingsApplyRead(&cx, om::rptr::kCliRegionTree, "*\n x^^ F\n"));
        CHECK(!cx.regions.treeBad);
        CHECK_STR(cx.regions.tree[1].name, "x^");
        CHECK(cx.regions.tree[1].home);

        Settings ca;   // '^' alone: a region named '^', not home
        CHECK(om::rptr::settingsApplyRead(&ca, om::rptr::kCliRegionListAllowed, "*,^"));
        CHECK(om::rptr::settingsApplyRead(&ca, om::rptr::kCliRegionListDenied, "-none-"));
        CHECK(om::rptr::settingsApplyRead(&ca, om::rptr::kCliRegionTree, "*\n ^\n"));
        CHECK(!ca.regions.treeBad);
        CHECK_STR(ca.regions.tree[1].name, "^");
        CHECK(!ca.regions.tree[1].home);

        Settings dd;   // '^' and home ('^^' printed)
        CHECK(om::rptr::settingsApplyRead(&dd, om::rptr::kCliRegionListAllowed, "*,^"));
        CHECK(om::rptr::settingsApplyRead(&dd, om::rptr::kCliRegionListDenied, "-none-"));
        CHECK(om::rptr::settingsApplyRead(&dd, om::rptr::kCliRegionTree, "*\n ^^ F\n"));
        CHECK(!dd.regions.treeBad);
        CHECK_STR(dd.regions.tree[1].name, "^");
        CHECK(dd.regions.tree[1].home);

        // The tree is only parsed when BOTH lists are present (regionRebuild returns before it otherwise), so
        // v117's "a trailing '^' is always the mark" is the rule in exactly the state that reaches the parser:
        // one list cut. Here the tree is complete but the lists are cut, so the lists are not the authority.
        Settings oneList;
        CHECK(om::rptr::settingsApplyRead(&oneList, om::rptr::kCliRegionListAllowed, "*,x^"));
        CHECK(om::rptr::settingsApplyRead(&oneList, om::rptr::kCliRegionTree, "*\n x^ F\n"));
        CHECK_EQ(oneList.regions.treeCount, 0);   // not parsed without both lists
    }

    // --- H6: when BOTH x and x^ are listed, a single " x^" token is read from the TREE's own lines, because
    // upstream prints one line per region. Two lines decide it; one token cannot, and then the lists' rows are
    // shown without nesting rather than the whole section being dropped.
    {
        Settings n;   // x and x^, x^ not home: "x" accounts for x, so "x^" is the region x^
        CHECK(om::rptr::settingsApplyRead(&n, om::rptr::kCliRegionListAllowed, "*,x,x^"));
        CHECK(om::rptr::settingsApplyRead(&n, om::rptr::kCliRegionListDenied, "-none-"));
        CHECK(om::rptr::settingsApplyRead(&n, om::rptr::kCliRegionTree, "*\n x\n x^\n"));
        CHECK(!n.regions.treeBad);
        CHECK(!n.regions.treeIncomplete);
        CHECK_EQ(n.regions.treeCount, 3);
        CHECK_STR(n.regions.tree[1].name, "x");
        CHECK(!n.regions.tree[1].home);
        CHECK_STR(n.regions.tree[2].name, "x^");
        CHECK(!n.regions.tree[2].home);
        CHECK(!n.regions.hasHome);
        CHECK(om::rptr::regionTreeComplete(n.regions));
        CHECK_EQ(n.regions.count, 3);   // wildcard + x + x^

        Settings h;   // x home, x^ not: two identical "x^" tokens; the first is x+home, the second is x^
        CHECK(om::rptr::settingsApplyRead(&h, om::rptr::kCliRegionListAllowed, "*,x,x^"));
        CHECK(om::rptr::settingsApplyRead(&h, om::rptr::kCliRegionListDenied, "-none-"));
        CHECK(om::rptr::settingsApplyRead(&h, om::rptr::kCliRegionTree, "*\n x^ F\n x^\n"));
        CHECK(!h.regions.treeBad);
        CHECK(!h.regions.treeIncomplete);
        CHECK_EQ(h.regions.treeCount, 3);
        CHECK_STR(h.regions.tree[1].name, "x");
        CHECK(h.regions.tree[1].home);
        CHECK(h.regions.tree[1].floodOn);
        CHECK_STR(h.regions.tree[2].name, "x^");
        CHECK(!h.regions.tree[2].home);
        CHECK_STR(h.regions.homeName, "x");
        CHECK(om::rptr::regionTreeComplete(h.regions));

        Settings amb;   // one token cannot name both: keep the lists' rows, no nesting/home, no treeBad drop
        CHECK(om::rptr::settingsApplyRead(&amb, om::rptr::kCliRegionListAllowed, "*,x,x^"));
        CHECK(om::rptr::settingsApplyRead(&amb, om::rptr::kCliRegionListDenied, "-none-"));
        CHECK(om::rptr::settingsApplyRead(&amb, om::rptr::kCliRegionTree, "*\n x^\n"));
        CHECK(!amb.regions.treeBad);
        CHECK(amb.regions.treeIncomplete);
        CHECK(amb.regions.incomplete);
        CHECK_EQ(amb.regions.treeCount, 0);
        CHECK_EQ(amb.regions.count, 3);   // wildcard + x + x^, from the lists
    }

    // --- F3: '^' is the home marker ONLY as the name token's LAST character. "A^B F" is the region A^B;
    // "si^ F" is si and home; "A^B^" is A^B and home. A repeater configured elsewhere with A^B parses.
    {
        Settings caret;
        CHECK(om::rptr::settingsApplyRead(&caret, om::rptr::kCliRegionListAllowed, "*,A^B"));
        CHECK(om::rptr::settingsApplyRead(&caret, om::rptr::kCliRegionListDenied, "-none-"));
        CHECK(om::rptr::settingsApplyRead(&caret, om::rptr::kCliRegionTree, "* F\n A^B F\n"));
        CHECK(!caret.regions.treeBad);
        CHECK_EQ(caret.regions.treeCount, 2);
        CHECK_STR(caret.regions.tree[1].name, "A^B");
        CHECK(!caret.regions.tree[1].home);
        CHECK(caret.regions.tree[1].floodOn);
        CHECK(caret.regions.homeKnown);
        CHECK(!caret.regions.hasHome);

        Settings si_home;
        CHECK(om::rptr::settingsApplyRead(&si_home, om::rptr::kCliRegionListAllowed, "*,si"));
        CHECK(om::rptr::settingsApplyRead(&si_home, om::rptr::kCliRegionListDenied, "-none-"));
        CHECK(om::rptr::settingsApplyRead(&si_home, om::rptr::kCliRegionTree, "*\n si^ F\n"));
        CHECK(!si_home.regions.treeBad);
        CHECK_STR(si_home.regions.tree[1].name, "si");
        CHECK(si_home.regions.tree[1].home);
        CHECK_STR(si_home.regions.homeName, "si");

        Settings both;
        CHECK(om::rptr::settingsApplyRead(&both, om::rptr::kCliRegionListAllowed, "*,A^B"));
        CHECK(om::rptr::settingsApplyRead(&both, om::rptr::kCliRegionListDenied, "-none-"));
        CHECK(om::rptr::settingsApplyRead(&both, om::rptr::kCliRegionTree, "*\n A^B^\n"));
        CHECK(!both.regions.treeBad);
        CHECK_STR(both.regions.tree[1].name, "A^B");
        CHECK(both.regions.tree[1].home);
        CHECK_STR(both.regions.homeName, "A^B");
    }
    {
        char why[96];
        CHECK(om::rptr::regionAddCheck(tree.regions, "a^b", why, sizeof(why)) ==
              om::rptr::RegionAddCheck::Caret);
        CHECK_STR(why, "'^' is not allowed (the repeater's tree uses it to mark the home region)");
    }

    // --- F8: both Remove-effect sentences survive, with the longest name the Add check allows (30 bytes).
    {
        char long_name[31];
        memset(long_name, 'a', 30);
        long_name[30] = '\0';
        char text[256];
        CHECK(om::rptr::confirmRegionRemoveText(text, sizeof(text), long_name, true, true) > 0);
        CHECK(strstr(text, "It is the default scope, so the default becomes <null>.") != nullptr);
        CHECK(strstr(text, "It is the home region, so there is no home region.") != nullptr);
        CHECK(strstr(text, "Save regions makes it survive a reboot.") != nullptr);
        CHECK_EQ(text[strlen(text) - 1], '.');
        CHECK_EQ((int)strlen(text), 186);
    }

    // ================================================================= S529 v118 round G
    // --- P3: the ONE-TIME linking of a legacy RPT1 record to a repeater contact. The rule is pure; the store
    // and the NVS side are device-only. Seven cases, plus the impersonation one twice.
    {
        using om::rptr::RememberedContact;
        // The RPT2 record is 84 bytes with no padding, and its two magics are the ones the NVS blobs carry.
        CHECK_EQ((int)sizeof(om::rptr::RememberedRecord), 84);
        CHECK_EQ((int)offsetof(om::rptr::RememberedRecord, key), 4);
        CHECK_EQ((int)offsetof(om::rptr::RememberedRecord, name), 36);
        CHECK_EQ((int)offsetof(om::rptr::RememberedRecord, password), 68);
        CHECK_EQ(om::rptr::kRememberedMagicRpt1, 0x52505431u);
        CHECK_EQ(om::rptr::kRememberedMagicRpt2, 0x52505432u);
        CHECK_EQ(om::rptr::kRememberedSlots, 4);
        RememberedContact c[3];
        auto key = [](RememberedContact& r, uint8_t a, uint8_t b, uint8_t cc, const char* name) {
            r.keyKnown = true;
            memset(r.key, 0, sizeof(r.key));
            r.key[0] = a;
            r.key[1] = b;
            r.key[2] = cc;
            snprintf(r.name, sizeof(r.name), "%s", name);
        };
        uint8_t out[32];

        // (1) a name match links
        key(c[0], 0xa1, 0xb2, 0xc3, "Argus");
        CHECK_EQ(om::rptr::rptrLegacyLink("Argus", c, 1, out), 1);
        CHECK_EQ(out[0], 0xa1);
        CHECK_EQ(out[2], 0xc3);

        // (2) a NAMELESS contact links by the hex of its OWN first 3 key bytes
        key(c[0], 0x01, 0x02, 0x03, "");
        CHECK_EQ(om::rptr::rptrLegacyLink("010203", c, 1, out), 1);
        CHECK_EQ(out[1], 0x02);
        CHECK_EQ(om::rptr::rptrLegacyLink("010204", c, 1, out), 0);   // a different hex: no link

        // (3) two contacts with the same name: ambiguous, NOT linked
        key(c[0], 0x11, 0x22, 0x33, "Argus");
        key(c[1], 0x44, 0x55, 0x66, "Argus");
        memset(out, 0, sizeof(out));
        CHECK_EQ(om::rptr::rptrLegacyLink("Argus", c, 2, out), 0);
        CHECK(out[0] == 0 && out[10] == 0);   // untouched

        // (4) sweep case 1: L is NAMED another repeater's hex and M is the nameless owner of that hex.
        // L's name is refused as an impersonation, and H1 makes that refusal VETO the hex match on M:
        // no contact gets the record (it may be L's own login; filing it under M would disclose it).
        key(c[0], 0x01, 0x02, 0x03, "a1b2c3");
        key(c[1], 0xa1, 0xb2, 0xc3, "");      // the nameless owner of a1b2c3 IS in the table too
        CHECK_EQ(om::rptr::rptrLegacyLink("a1b2c3", c, 1, out), 0);   // only the refused name present
        CHECK_EQ(om::rptr::rptrLegacyLink("a1b2c3", c, 2, out), 0);   // H1: refused-name veto wins
        CHECK_EQ(out[0], 0);

        // (4b) sweep probes A/B: the hex branch applies whether or not the contact now has a name, and it
        // uses the contact's OWN first 3 key bytes (not whatever its name happens to look like).
        key(c[0], 0xa1, 0xb2, 0xc3, "Argus");   // probe A: the repeater got a name after login
        CHECK_EQ(om::rptr::rptrLegacyLink("a1b2c3", c, 1, out), 1);
        CHECK_EQ(out[0], 0xa1);
        key(c[0], 0xa1, 0xb2, 0xc3, "cafe01");  // probe B: a name that is valid but not its own hex
        CHECK_EQ(om::rptr::rptrLegacyLink("a1b2c3", c, 1, out), 1);
        CHECK_EQ(om::rptr::rptrLegacyLink("cafe01", c, 1, out), 0);   // its own 6-hex name is refused

        // (4c) a contact named its OWN hex matches by BOTH rules but is counted ONCE.
        key(c[0], 0xa1, 0xb2, 0xc3, "a1b2c3");
        CHECK_EQ(om::rptr::rptrLegacyLink("a1b2c3", c, 1, out), 1);
        CHECK_EQ(out[1], 0xb2);

        // (5) a contact named its OWN hex links by name
        key(c[0], 0xde, 0xad, 0xbe, "deadbe");
        CHECK_EQ(om::rptr::rptrLegacyLink("deadbe", c, 1, out), 1);
        CHECK_EQ(out[2], 0xbe);

        // (6) no contact at all: unlinked (kept for the next boot)
        CHECK_EQ(om::rptr::rptrLegacyLink("Argus", nullptr, 0, out), 0);
        CHECK_EQ(om::rptr::rptrLegacyLink("Argus", c, 0, out), 0);

        // (7) a contact without a full key never matches, and an empty record name never links
        key(c[0], 0xa1, 0xb2, 0xc3, "Argus");
        c[0].keyKnown = false;
        CHECK_EQ(om::rptr::rptrLegacyLink("Argus", c, 1, out), 0);
        c[0].keyKnown = true;
        CHECK_EQ(om::rptr::rptrLegacyLink("", c, 1, out), 0);

        // (8) H1 name-only collision: the old owner's row is gone, another contact now carries its name.
        // An RPT1 record cannot tell them apart; v117 had the same exposure by name, so it links (and the
        // code comment says so).
        key(c[0], 0xde, 0xad, 0xbe, "Argus");
        CHECK_EQ(om::rptr::rptrLegacyLink("Argus", c, 1, out), 1);
        CHECK_EQ(out[0], 0xde);
    }

    // --- H3: a fresh save that reuses a converted slot must release that legacy slot's lcv bit in the same
    // meta write. 0xFF (no legacy source) leaves the mask alone.
    {
        CHECK_EQ(om::rptr::rptrLegacyMetaOnOverwrite(0x0F, 2), 0x0B);
        CHECK_EQ(om::rptr::rptrLegacyMetaOnOverwrite(0x05, 0), 0x04);
        CHECK_EQ(om::rptr::rptrLegacyMetaOnOverwrite(0x0F, 0xFF), 0x0F);
        CHECK_EQ(om::rptr::rptrLegacyMetaOnOverwrite(0x0F, 4), 0x0F);
        CHECK_EQ(om::rptr::rptrLegacyMetaOnOverwrite(0xF0, 1), 0xF0);   // high bits are not invented
    }

    // --- P3: the slot decision the device applies. A converted legacy slot is never converted twice (so the
    // second boot writes no second record), and a FULL keyed table is never overwritten.
    {
        const bool free4[4] = {false, false, false, false};
        const bool full4[4] = {true, true, true, true};
        CHECK_EQ(om::rptr::rptrLegacySlotPlan(0, 0, false, free4), 0);
        CHECK_EQ(om::rptr::rptrLegacySlotPlan(0, 2, false, free4), 0);
        // Two runs over the same legacy slot: exactly ONE keyed record is written.
        uint8_t mask   = 0;
        int     writes = 0;
        for (int run = 0; run < 2; ++run) {
            const int plan = om::rptr::rptrLegacySlotPlan(mask, 1, false, free4);
            if (plan >= 0) {
                ++writes;
                mask |= (uint8_t)(1u << 1);
            }
        }
        CHECK_EQ(writes, 1);
        CHECK_EQ(om::rptr::rptrLegacySlotPlan(mask, 1, false, free4), -2);   // already converted
        // All four slots full: Skip (-1), NOT converted, so the next boot tries again.
        CHECK_EQ(om::rptr::rptrLegacySlotPlan(0, 1, false, full4), -1);
        // The keyed record is already there: no duplicate, mark converted only.
        CHECK_EQ(om::rptr::rptrLegacySlotPlan(0, 1, true, free4), -3);
        CHECK_EQ(om::rptr::rptrLegacySlotPlan(0, 4, false, free4), -1);      // out of range
    }

    // --- G2: Remove is refused on a CUT tree (the v117 gate only checked haveTree/treeBad) and allowed on a
    // complete tree with no children. The tree here has a child under "a" and b as home.
    {
        char why[96];
        Settings cut = tree;
        cut.regions.incomplete = true;   // the F6 state: rows from the lists, treeCount == 0
        CHECK(om::rptr::regionRemoveCheck(cut.regions, "c", why, sizeof(why)) ==
              om::rptr::RegionRemoveCheck::Cut);
        CHECK_STR(why, "The region list is cut off: Remove is off here");
        CHECK(om::rptr::regionRemoveCheck(tree.regions, "c", why, sizeof(why)) ==
              om::rptr::RegionRemoveCheck::Ok);
        CHECK(om::rptr::regionRemoveCheck(tree.regions, "a", why, sizeof(why)) ==
              om::rptr::RegionRemoveCheck::Children);
        CHECK(strstr(why, "Remove the regions under #a first") != nullptr);
        Settings none;
        CHECK(om::rptr::regionRemoveCheck(none.regions, "c", why, sizeof(why)) ==
              om::rptr::RegionRemoveCheck::NotRead);
    }

    // --- G5: the picker focus is clamped to total-1 (and 0 when total is 0), so a re-read that shrinks the
    // list cannot strand it past the end where Enter finds no parent.
    {
        CHECK_EQ(om::rptr::regionFocusClamp(19, 15), 14);
        CHECK_EQ(om::rptr::regionFocusClamp(14, 15), 14);
        CHECK_EQ(om::rptr::regionFocusClamp(0, 0), 0);
        CHECK_EQ(om::rptr::regionFocusClamp(7, 0), 0);
        CHECK_EQ(om::rptr::regionFocusClamp(-3, 5), 0);
        // and the page's viewport rule then always has the focus inside its window
        for (int total = 0; total <= 20; ++total) {
            const int focus = om::rptr::regionFocusClamp(40, total);
            CHECK(focus == (total > 0 ? total - 1 : 0));
            CHECK(total == 0 || (focus >= 0 && focus < total));
        }
    }

    // --- F5: the picker viewport keeps the focus in a window of `visible` rows with the least movement.
    // At 800x480 the parent picker fits 10 rows ((448 - 80 - 38 - 22) / 30).
    {
        CHECK_EQ(om::rptr::regionListFirst(0, 0, 18, 10), 0);
        CHECK_EQ(om::rptr::regionListFirst(0, 9, 18, 10), 0);    // still inside the first window
        CHECK_EQ(om::rptr::regionListFirst(0, 10, 18, 10), 1);   // one row down
        CHECK_EQ(om::rptr::regionListFirst(1, 10, 18, 10), 1);   // no jump while inside
        CHECK_EQ(om::rptr::regionListFirst(8, 17, 18, 10), 8);   // last row: the window ends there
        CHECK_EQ(om::rptr::regionListFirst(8, 7, 18, 10), 7);    // focus above the window pulls it up
        CHECK_EQ(om::rptr::regionListFirst(0, 0, 5, 10), 0);     // fewer rows than fit
        CHECK_EQ(om::rptr::regionListFirst(3, 2, 4, 10), 0);     // a stale first is clamped
        for (int focus = 0; focus < 18; ++focus) {
            const int first = om::rptr::regionListFirst(0, focus, 18, 10);
            CHECK(focus >= first && focus < first + 10);
            CHECK(first >= 0 && first + 10 <= 18);
        }
    }
}

}  // namespace

int main() {
    load();
    char got[65];
    static const char* d = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        got[2 * i] = d[g_self.pub[i] >> 4];
        got[2 * i + 1] = d[g_self.pub[i] & 0xF];
    }
    got[64] = '\0';
    CHECK_STR(got, kSelfPub);
    uint8_t want_secret[32];
    fromHex(want_secret, sizeof(want_secret), kSecret);
    CHECK(memcmp(g_secret, want_secret, 32) == 0);

    testScanFrame();
    testLoginFrames();
    testStatusRequestFrame();
    testScanAnswer();
    testLoginReply();
    testStatusReply();
    testPingReplyRouting();
    testPingSheetSignalRow();
    testFoundList();
    testFoundListOrder();
    testFoundListHeardOrderS529();
    testFoundListPriority();
    testPassword();
    testPasswordCommand();
    testLoginMachine();
    testFormatting();
    testCliFrames();
    testCliAnswerIsATxtMsg();
    testCliAnswersPerCommand();
    testCliActionAnswers();
    testCliAnswerKinds();
    testCliLines();
    testCliTypedPosition();
    testConfirmWords();
    testRptr2bRows();
    testSettingsEnterRule();
    testLoginRetryRule();
    testRptrRegions();
    testCliPending();
    testLateAnswerWindow();
    testStatusPendingWindow();
    testJunk();

    printf("%d checks, %d failure(s)\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
