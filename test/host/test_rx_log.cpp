// SPDX-License-Identifier: MIT
// S524 round 5: the HEARD ring's rules — newest-first filtered view, duplicate copies, 24 h, the 200 cap.
#include <stdio.h>
#include <string.h>
#include <string>

#include "rx_log.h"

#include "mc_dm.h"
#include "mc_wire.h"

namespace {

int g_checks = 0;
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

om::mc::RxRow row(uint32_t fp, uint32_t ts, om::mc::RxKind kind, const char* label) {
    om::mc::RxRow r;
    r.fp       = fp;
    r.local_ts = ts;
    r.kind     = (uint8_t)kind;
    snprintf(r.label, sizeof(r.label), "%s", label);
    return r;
}

void testNewestFirstAndFilter() {
    om::mc::RxLog l;
    CHECK(l.rows != nullptr);
    CHECK_EQ(l.cap, om::mc::kRxLogCap);

    CHECK(om::mc::rxLogPush(l, row(1, 1000, om::mc::RxKind::Msg, "A"), 1000));
    CHECK(om::mc::rxLogPush(l, row(2, 1001, om::mc::RxKind::Other, "B"), 1001));
    CHECK(om::mc::rxLogPush(l, row(3, 1002, om::mc::RxKind::Advert, "C"), 1002));
    CHECK(om::mc::rxLogPush(l, row(4, 1003, om::mc::RxKind::Dm, "D"), 1003));
    CHECK_EQ(l.count, 4);

    // Default: messages + DMs + adverts, newest first (D, C, A); the Other row is hidden.
    CHECK_EQ(om::mc::rxLogViewCount(l, false), 3);
    CHECK_EQ(om::mc::rxLogViewIndex(l, false, 0), 3);   // D
    CHECK_EQ(om::mc::rxLogViewIndex(l, false, 1), 2);   // C
    CHECK_EQ(om::mc::rxLogViewIndex(l, false, 2), 0);   // A
    CHECK_EQ(om::mc::rxLogViewIndex(l, false, 3), -1);

    // All: newest first (D, C, B, A).
    CHECK_EQ(om::mc::rxLogViewCount(l, true), 4);
    CHECK_EQ(om::mc::rxLogViewIndex(l, true, 0), 3);
    CHECK_EQ(om::mc::rxLogViewIndex(l, true, 1), 2);
    CHECK_EQ(om::mc::rxLogViewIndex(l, true, 2), 1);
    CHECK_EQ(om::mc::rxLogViewIndex(l, true, 3), 0);
    CHECK(strcmp(om::mc::rxLogAt(l, 0)->label, "A") == 0);
}

void testDuplicateKeepsTheRow() {
    om::mc::RxLog l;
    CHECK(om::mc::rxLogPush(l, row(77, 1000, om::mc::RxKind::Msg, "A"), 1000));
    CHECK_EQ(l.count, 1);
    CHECK_EQ(om::mc::rxLogAt(l, 0)->copies, 1);

    // Same fingerprint, a repeater's copy with one more hash: still ONE row, one more copy.
    om::mc::RxRow again = row(77, 1001, om::mc::RxKind::Msg, "A");
    again.hops = 3;
    CHECK(!om::mc::rxLogPush(l, again, 1001));
    CHECK_EQ(l.count, 1);
    CHECK_EQ(om::mc::rxLogAt(l, 0)->copies, 2);

    CHECK(om::mc::rxLogNoteCopy(l, 77));
    CHECK_EQ(om::mc::rxLogAt(l, 0)->copies, 3);
    CHECK(!om::mc::rxLogNoteCopy(l, 999));
}

void testAgeAndCap() {
    om::mc::RxLog l;
    CHECK(om::mc::rxLogPush(l, row(1, 1000, om::mc::RxKind::Msg, "old"), 1000));
    CHECK(om::mc::rxLogPush(l, row(2, 1000 + om::mc::kRxMaxAgeS + 5, om::mc::RxKind::Msg, "new"),
                            1000 + om::mc::kRxMaxAgeS + 5));
    CHECK_EQ(l.count, 1);   // the 24 h row was dropped at push time
    CHECK_EQ(l.count, 1);
    CHECK(std::string(om::mc::rxLogAt(l, 0)->label) == std::string("new"));

    // The 200 cap evicts the oldest, never the newest.
    om::mc::RxLog big;
    for (uint32_t i = 0; i < om::mc::kRxLogCap + 5; ++i) {
        CHECK(om::mc::rxLogPush(big, row(100 + i, 2000 + i, om::mc::RxKind::Msg, "x"), 2000 + i));
    }
    CHECK_EQ(big.count, om::mc::kRxLogCap);
    CHECK_EQ(big.rev, om::mc::kRxLogCap + 5);
    CHECK(!om::mc::rxLogFind(big, 100, nullptr));                  // the first were evicted
    CHECK(om::mc::rxLogFind(big, 100 + om::mc::kRxLogCap + 4, nullptr));
}

void testAnnotateAndRemoveOwnEcho() {
    om::mc::RxLog l;
    CHECK(om::mc::rxLogPush(l, row(5, 1000, om::mc::RxKind::Other, ""), 1000));
    CHECK(om::mc::rxLogAnnotate(l, 5, (uint8_t)om::mc::RxKind::Dm, "ERA-3"));
    CHECK_EQ((int)om::mc::rxLogAt(l, 0)->kind, (int)om::mc::RxKind::Dm);
    CHECK(std::string(om::mc::rxLogAt(l, 0)->label) == std::string("ERA-3"));

    CHECK(om::mc::rxLogRemove(l, 5));
    CHECK_EQ(l.count, 0);
    CHECK(!om::mc::rxLogRemove(l, 5));
}

// S524 r6: the HEARD panel's box is kept by the TRANSMISSION's fingerprint, so a packet arriving at the top of
// the newest-first view must not move it onto a different row. When that row leaves the ring, clamp to nearest.
void testViewSelectionKeepsTheTransmission() {
    const uint32_t fps[4] = {404, 303, 202, 101};   // newest first
    CHECK_EQ(om::mc::rxLogSelIndexForFp(fps, 4, 303, 99), 1);
    CHECK_EQ(om::mc::rxLogSelIndexForFp(fps, 4, 101, 0), 3);

    // A new row at the top shifts every index by one; the SAME transmission is now index 2, and the box follows.
    const uint32_t after[5] = {505, 404, 303, 202, 101};
    CHECK_EQ(om::mc::rxLogSelIndexForFp(after, 5, 303, 1), 2);

    // Gone from the ring: the nearest slot (the clamped previous index), never a stale or out-of-range value.
    CHECK_EQ(om::mc::rxLogSelIndexForFp(fps, 4, 999, 3), 3);
    CHECK_EQ(om::mc::rxLogSelIndexForFp(fps, 4, 999, 9), 3);
    CHECK_EQ(om::mc::rxLogSelIndexForFp(fps, 4, 0, 2), 2);   // no fingerprint yet: the current slot
    CHECK_EQ(om::mc::rxLogSelIndexForFp(nullptr, 4, 303, 1), 1);
    CHECK_EQ(om::mc::rxLogSelIndexForFp(fps, 0, 303, 1), 0);
}

// S524 r7: the HEARD row's TYPE tag. Every PAYLOAD_TYPE_* the panel names, and the two-hex fallback for the
// values MeshCore leaves unnamed (0x0C..0x0E today).
void checkTag(uint8_t type, const char* want) {
    char tag[8] = {0};
    om::mc::rxTypeTag(type, tag);
    CHECK(std::string(tag) == std::string(want));
}

void testTypeTags() {
    checkTag(meshcore::kTypeReq, "REQ");
    checkTag(meshcore::kTypeResponse, "RESP");
    checkTag(meshcore::kTypeTxtMsg, "DM");
    checkTag(meshcore::kTypeAck, "ACK");
    checkTag(meshcore::kTypeAdvert, "ADV");
    checkTag(meshcore::kTypeGrpTxt, "MSG");
    checkTag(meshcore::kTypeGrpData, "GDATA");
    checkTag(meshcore::kTypeAnonReq, "ANON");
    checkTag(meshcore::kTypePath, "PATH");
    checkTag(meshcore::kTypeTrace, "TRACE");
    checkTag(meshcore::kTypeMultipart, "MULTI");
    checkTag(meshcore::kTypeControl, "CTRL");
    checkTag(meshcore::kTypeRawCustom, "RAW");
    checkTag(0x0C, "0C");
    checkTag(0x0E, "0E");
}

}  // namespace

int main() {
    testNewestFirstAndFilter();
    testDuplicateKeepsTheRow();
    testAgeAndCap();
    testAnnotateAndRemoveOwnEcho();
    testViewSelectionKeepsTheTransmission();
    testTypeTags();
    if (g_failures == 0) printf("rx_log: %d checks OK\n", g_checks);
    return g_failures == 0 ? 0 : 1;
}
