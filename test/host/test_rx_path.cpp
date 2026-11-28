// SPDX-License-Identifier: MIT
// S524 round 5: hash -> positioned contact resolution (the whole-route rule), sender end, and the honesty rules.
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "rx_path.h"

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

int addContact(om::mc::ContactStore& s, const uint8_t* key, uint8_t type, const char* name, int32_t lat_e6,
               int32_t lon_e6, bool has_pos = true) {
    if (s.count >= s.cap) return -1;
    const int i = (int)s.count++;
    om::mc::Contact& c = s.c[i];
    c = om::mc::Contact{};
    memcpy(c.pub, key, 32);
    if (c.pub[4] == 0) c.pub[4] = 0xA5;   // a full key, never a prefix-only row
    snprintf(c.name, sizeof(c.name), "%s", name);
    c.type         = type;
    c.has_position = has_pos;
    c.lat_e6       = lat_e6;
    c.lon_e6       = lon_e6;
    return i;
}

void key2(uint8_t* out, uint8_t a, uint8_t b) {
    memset(out, 0, 32);
    out[0] = a;
    out[1] = b;
    out[2] = 0x99;
    out[3] = 0x42;
    out[4] = 0x11;
}

void key3(uint8_t* out, uint8_t a, uint8_t b, uint8_t c3) {
    memset(out, 0, 32);
    out[0] = a;
    out[1] = b;
    out[2] = c3;
    out[3] = 0x42;
    out[4] = 0x11;
}

void testUniquePath2Byte() {
    om::mc::ContactStore s;
    uint8_t ka[32], kb[32];
    key2(ka, 0x11, 0x22);
    key2(kb, 0x55, 0x66);
    const int ia = addContact(s, ka, (uint8_t)om::mc::NodeType::Repeater, "RPTR-A", 46050000, 14500000);
    const int ib = addContact(s, kb, (uint8_t)om::mc::NodeType::Repeater, "RPTR-B", 46100000, 14600000);

    const uint8_t path[] = {0x11, 0x22, 0x55, 0x66};
    om::mc::RxPathResult r;
    CHECK(om::mc::resolveRxPath(s, path, 2, 2, &r));
    CHECK_EQ(r.count, 2);
    CHECK_EQ(r.placed, 2);
    CHECK(!r.partial);
    CHECK_EQ(r.hop[0].node, ia);
    CHECK_EQ(r.hop[1].node, ib);
    CHECK(!r.hop[0].ambiguous);
    CHECK(!r.hop[1].ambiguous);
    CHECK(strcmp(r.hop[0].label, "RPTR-A") == 0);
    CHECK(strcmp(r.hop[1].label, "RPTR-B") == 0);
}

void testUniquePath3Byte() {
    om::mc::ContactStore s;
    uint8_t ka[32], kb[32];
    key3(ka, 0x11, 0x22, 0x33);
    key3(kb, 0x55, 0x66, 0x77);
    const int ia = addContact(s, ka, (uint8_t)om::mc::NodeType::Repeater, "RPTR-3A", 46050000, 14500000);
    const int ib = addContact(s, kb, (uint8_t)om::mc::NodeType::Repeater, "RPTR-3B", 46100000, 14600000);

    const uint8_t path[] = {0x11, 0x22, 0x33, 0x55, 0x66, 0x77};
    om::mc::RxPathResult r;
    CHECK(om::mc::resolveRxPath(s, path, 2, 3, &r));
    CHECK_EQ(r.placed, 2);
    CHECK_EQ(r.hop[0].node, ia);
    CHECK_EQ(r.hop[1].node, ib);
}

void testAmbiguousWithinMargin() {
    om::mc::ContactStore s;
    uint8_t ka[32], kb[32];
    key2(ka, 0xAA, 0xBB);
    key2(kb, 0xAA, 0xBB);
    kb[4] = 0x22;
    addContact(s, ka, (uint8_t)om::mc::NodeType::Chat, "ONE", 46050000, 14500000);
    addContact(s, kb, (uint8_t)om::mc::NodeType::Chat, "TWO", 46060000, 14510000);

    const uint8_t path[] = {0xAA, 0xBB};
    om::mc::RxPathResult r;
    CHECK(om::mc::resolveRxPath(s, path, 1, 2, &r));
    CHECK_EQ(r.placed, 1);
    CHECK(r.hop[0].ambiguous);   // both candidates give the same score within 12 km
    CHECK(strcmp(r.hop[0].label, "aabb") == 0);   // two matching keys name nobody
}

void testUnresolvedMiddleHop() {
    om::mc::ContactStore s;
    uint8_t ka[32], kb[32];
    key2(ka, 0x11, 0x22);
    key2(kb, 0x55, 0x66);
    addContact(s, ka, (uint8_t)om::mc::NodeType::Repeater, "A", 46050000, 14500000);
    addContact(s, kb, (uint8_t)om::mc::NodeType::Repeater, "B", 46100000, 14600000);

    const uint8_t path[] = {0x11, 0x22, 0xDE, 0xAD, 0x55, 0x66};
    om::mc::RxPathResult r;
    CHECK(om::mc::resolveRxPath(s, path, 3, 2, &r));
    CHECK_EQ(r.count, 3);
    CHECK_EQ(r.placed, 2);
    CHECK(r.partial);
    CHECK_EQ(r.hop[1].node, -1);   // a GAP, never a guess
}

void testLinkPenaltyAndNearerCandidate() {
    CHECK(fabs(om::mc::rxPathLinkCostKm(80.0) - 80.0) < 1e-9);
    CHECK(fabs(om::mc::rxPathLinkCostKm(100.0) - (100.0 + 500.0 + 4.0 * 20.0)) < 1e-9);

    om::mc::ContactStore s;
    uint8_t k0[32], kfar[32], knear[32];
    key2(k0, 0x10, 0x20);
    key2(kfar, 0x30, 0x40);
    key2(knear, 0x30, 0x40);
    knear[4] = 0x33;
    const int ifar  = addContact(s, kfar, (uint8_t)om::mc::NodeType::Repeater, "FAR", 3000000, 1000000);
    const int inear = addContact(s, knear, (uint8_t)om::mc::NodeType::Repeater, "NEAR", 1090000, 1000000);
    addContact(s, k0, (uint8_t)om::mc::NodeType::Repeater, "START", 1000000, 1000000);

    const uint8_t path[] = {0x10, 0x20, 0x30, 0x40};
    om::mc::RxPathResult r;
    CHECK(om::mc::resolveRxPath(s, path, 2, 2, &r));
    CHECK_EQ(r.placed, 2);
    CHECK_EQ(r.hop[1].node, inear);   // ~10 km beats ~220 km; the far one is not within 12 km of the best
    CHECK(r.hop[1].node != ifar);
    CHECK(!r.hop[1].ambiguous);
}

void testRepeaterPreferred() {
    om::mc::ContactStore s;
    uint8_t kc[32], kr[32];
    key2(kc, 0x77, 0x88);
    key2(kr, 0x77, 0x88);
    kr[4] = 0x44;
    const int chat = addContact(s, kc, (uint8_t)om::mc::NodeType::Chat, "CHAT", 46050000, 14500000);
    const int rptr = addContact(s, kr, (uint8_t)om::mc::NodeType::Repeater, "RPTR", 47000000, 15000000);

    const uint8_t path[] = {0x77, 0x88};
    om::mc::RxPathResult r;
    CHECK(om::mc::resolveRxPath(s, path, 1, 2, &r));
    CHECK_EQ(r.placed, 1);
    CHECK_EQ(r.hop[0].node, rptr);   // repeaters preferred: the chat candidate is not even considered
    CHECK(r.hop[0].node != chat);
    CHECK(!r.hop[0].ambiguous);
}

void testSenderUniqueNameOnly() {
    om::mc::ContactStore s;
    uint8_t ka[32], kb[32], kc[32];
    key2(ka, 0x01, 0x02);
    key2(kb, 0x03, 0x04);
    key2(kc, 0x05, 0x06);
    const int ia = addContact(s, ka, 1, "UNIQUE", 46050000, 14500000);
    addContact(s, kb, 1, "TWIN", 46060000, 14510000);
    addContact(s, kc, 1, "TWIN", 46070000, 14520000);

    CHECK_EQ(om::mc::rxPathSenderNode(s, "UNIQUE"), ia);
    CHECK_EQ(om::mc::rxPathSenderNode(s, "TWIN"), -1);   // two contacts, names nobody
    CHECK_EQ(om::mc::rxPathSenderNode(s, "NOPE"), -1);
    CHECK_EQ(om::mc::rxPathSenderNode(s, ""), -1);
}

}  // namespace

// S525 r4: with My position set, the LAST hop's cost ends at us, so the repeater on our side of the same
// hash wins. Without it the answer is exactly the old one (the nearer candidate to the previous hop).
void testOwnPositionEndAnchor() {
    om::mc::ContactStore s;
    uint8_t             k1[32], ka[32], kb[32];
    key2(k1, 0x21, 0x22);
    key2(ka, 0x55, 0x66);
    key2(kb, 0x55, 0x66);   // the SAME last hash: two candidate repeaters
    kb[5] = 0x77;           // ... with different full keys, as two real repeaters would have
    // First hop near (46.00, 14.00). Candidate A is next to it; candidate B is ~40 km away towards me.
    addContact(s, k1, (uint8_t)om::mc::NodeType::Repeater, "R-FIRST", 46000000, 14000000);
    const int ia = addContact(s, ka, (uint8_t)om::mc::NodeType::Repeater, "R-NEAR-HOP", 46010000, 14010000);
    const int ib = addContact(s, kb, (uint8_t)om::mc::NodeType::Repeater, "R-NEAR-ME", 46500000, 14500000);
    CHECK(ia >= 0 && ib >= 0 && ib != ia);

    // One hop, hash 2 bytes: only the two shared-hash repeaters are candidates.
    const uint8_t path[] = {0x55, 0x66};
    om::mc::RxPathResult r;
    CHECK(om::mc::resolveRxPath(s, path, 1, 2, &r));
    CHECK_EQ(r.hop[0].node, ia);   // old behaviour: the only anchor is nothing, tie -> first candidate

    // Two hops: first repeater unique, last hash ambiguous. Without me A (nearer the first hop) wins.
    const uint8_t path2[] = {0x21, 0x22, 0x55, 0x66};
    CHECK(om::mc::resolveRxPath(s, path2, 2, 2, &r));
    CHECK_EQ(r.count, 2);
    CHECK_EQ(r.hop[1].node, ia);

    // With me at (46.70, 14.70) — next to B — the end anchor flips the choice to B.
    CHECK(om::mc::resolveRxPath(s, path2, 2, 2, &r, true, 46700000, 14700000));
    CHECK_EQ(r.count, 2);
    CHECK_EQ(r.hop[1].node, ib);

    // Refusing a non-drawable own position keeps the old answer (never a guessed anchor).
    CHECK(om::mc::resolveRxPath(s, path2, 2, 2, &r, true, 0, 0));
    CHECK_EQ(r.hop[1].node, ia);
}

int main() {
    testUniquePath2Byte();
    testUniquePath3Byte();
    testAmbiguousWithinMargin();
    testUnresolvedMiddleHop();
    testLinkPenaltyAndNearerCandidate();
    testRepeaterPreferred();
    testSenderUniqueNameOnly();
    testOwnPositionEndAnchor();
    if (g_failures == 0) printf("rx_path: %d checks OK\n", g_checks);
    return g_failures == 0 ? 0 : 1;
}
