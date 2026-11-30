// SPDX-License-Identifier: MIT
// Host tests for the chat time row (S515/EST-462): the last-repeater resolver, the dim head-line formatter and
// the pixel box that keeps it away from the age column.
//
// Two rules here are the kind that fail silently on the glass: a hop hash that matches TWO contacts must never
// be shown as a name, and a message restored from an old (v57) record must show NO hop count — its hops byte was
// a fake 0/1, not a measurement.
#include <stdio.h>
#include <string.h>

#include "chat_meta.h"
#include "mc_store.h"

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

#define CHECK_STR(got, want)                                                          \
  do {                                                                                \
    ++g_checks;                                                                       \
    if (strcmp((got), (want)) != 0) {                                                 \
      printf("FAIL %s:%d  \"%s\" != \"%s\"\n", __FILE__, __LINE__, (got), (want));     \
      ++g_failures;                                                                   \
      return;                                                                         \
    }                                                                                 \
  } while (0)

// A contact whose key starts with the bytes given, padded with a non-zero tail so it is a FULL key (a row whose
// bytes 4..31 are zero is a prefix-only placeholder and must never name a hop). `seed` keeps two rows with the
// same prefix DIFFERENT keys.
void addContact(om::mc::ContactStore& s, const uint8_t* head, size_t head_len, const char* name,
                uint8_t seed = 0) {
    uint8_t pub[32];
    for (size_t i = 0; i < sizeof(pub); ++i) pub[i] = (uint8_t)(0xA0 + i + seed);
    for (size_t i = 0; i < head_len && i < sizeof(pub); ++i) pub[i] = head[i];
    om::mc::contactsUpsert(s, pub, name, 2, 1, 100, 100, 0, 0);
}

void test_resolver_unique_one_byte() {
    om::mc::ContactStore s;
    const uint8_t        head[1] = {0x42};
    addContact(s, head, 1, "TEST-RPT-A");
    char out[40];
    CHECK_EQ(om::mc::pathHopLabel(s, head, 1, out, sizeof(out)), true);
    CHECK_STR(out, "TEST-RPT-A");
}

void test_resolver_unique_two_bytes() {
    om::mc::ContactStore s;
    const uint8_t        head[2] = {0x86, 0xa8};
    addContact(s, head, 2, "TEST-RPT-B");
    char out[40];
    CHECK_EQ(om::mc::pathHopLabel(s, head, 2, out, sizeof(out)), true);
    CHECK_STR(out, "TEST-RPT-B");
}

void test_resolver_unique_three_bytes() {
    om::mc::ContactStore s;
    const uint8_t        head[3] = {0x11, 0x22, 0x33};
    addContact(s, head, 3, "TEST-RPT-C");
    char out[40];
    CHECK_EQ(om::mc::pathHopLabel(s, head, 3, out, sizeof(out)), true);
    CHECK_STR(out, "TEST-RPT-C");
}

void test_resolver_two_matches_is_hex() {
    om::mc::ContactStore s;
    const uint8_t        head[2] = {0x86, 0xa8};
    addContact(s, head, 2, "TEST-RPT-B");   // same first two bytes, different tails
    addContact(s, head, 2, "TEST-RPT-D", 7);
    char out[40];
    CHECK_EQ(om::mc::pathHopLabel(s, head, 2, out, sizeof(out)), false);
    CHECK_STR(out, "86a8");                  // never a guess between two
}

void test_resolver_no_match_is_hex() {
    om::mc::ContactStore s;
    const uint8_t        head[2] = {0x86, 0xa8};
    addContact(s, head, 2, "TEST-RPT-B");
    const uint8_t miss[2] = {0x77, 0x01};
    char          out[40];
    CHECK_EQ(om::mc::pathHopLabel(s, miss, 2, out, sizeof(out)), false);
    CHECK_STR(out, "7701");
}

void test_resolver_ignores_a_prefix_only_row() {
    om::mc::ContactStore s;
    uint8_t              pub[32] = {0};
    pub[0] = 0x86;
    pub[1] = 0xa8;                            // bytes 4..31 stay zero -> an incomplete key
    om::mc::contactsUpsert(s, pub, "GHOST", 1, 0, 0, 0, 0, 0);
    const uint8_t head[2] = {0x86, 0xa8};
    char          out[40];
    CHECK_EQ(om::mc::pathHopLabel(s, head, 2, out, sizeof(out)), false);
    CHECK_STR(out, "86a8");
}

void test_formatter_direct() {
    om::mc::MsgMeta m;
    m.hops_known = true;
    m.hops       = 0;
    m.signal_dbm = -98;   // S524: the signal replaces the frame size
    char out[om::mc::kChatMetaCap];
    om::mc::chatMetaText(m, out, sizeof(out));
    CHECK_STR(out, "direct \xC2\xB7 -98 dBm");
}

void test_formatter_direct_without_signal() {
    om::mc::MsgMeta m;
    m.hops_known = true;
    m.hops       = 0;
    char out[om::mc::kChatMetaCap];
    om::mc::chatMetaText(m, out, sizeof(out));
    CHECK_STR(out, "direct \xC2\xB7 no reading");
}

void test_formatter_n_hops_with_via_and_copies() {
    om::mc::MsgMeta m;
    m.hops_known = true;
    m.hops       = 3;
    snprintf(m.via, sizeof(m.via), "%s", "TEST-RPT-A");
    m.signal_dbm = -98;
    m.copies     = 2;
    char out[om::mc::kChatMetaCap];
    om::mc::chatMetaText(m, out, sizeof(out));
    CHECK_STR(out, "3 hops via TEST-RPT-A \xC2\xB7 -98 dBm \xC2\xB7 heard 3\xC3\x97");
}

void test_formatter_one_hop_singular() {
    om::mc::MsgMeta m;
    m.hops_known = true;
    m.hops       = 1;
    snprintf(m.via, sizeof(m.via), "%s", "86a8");
    char out[om::mc::kChatMetaCap];
    om::mc::chatMetaText(m, out, sizeof(out));
    CHECK_STR(out, "1 hop via 86a8 \xC2\xB7 no reading");
}

void test_formatter_n_hops_without_via() {
    om::mc::MsgMeta m;
    m.hops_known = true;
    m.hops       = 3;
    m.signal_dbm = -98;
    m.copies     = 2;
    char out[om::mc::kChatMetaCap];
    om::mc::chatMetaText(m, out, sizeof(out));
    CHECK_STR(out, "3 hops \xC2\xB7 -98 dBm \xC2\xB7 heard 3\xC3\x97");
}

void test_formatter_restored_old_record_is_empty() {
    om::mc::MsgMeta m;   // a v57 record: hops unknown, no signal, no copies
    char out[om::mc::kChatMetaCap];
    om::mc::chatMetaText(m, out, sizeof(out));
    CHECK_STR(out, "");
}

void test_formatter_restored_new_record_keeps_hops_not_signal() {
    om::mc::MsgMeta m;   // path is in the record; the signal is not
    m.hops_known = true;
    m.hops       = 2;
    snprintf(m.via, sizeof(m.via), "%s", "TEST-RPT-B");
    m.signal_dbm = 0;
    m.copies     = 0;
    char out[om::mc::kChatMetaCap];
    om::mc::chatMetaText(m, out, sizeof(out));
    CHECK_STR(out, "2 hops via TEST-RPT-B \xC2\xB7 no reading");
}

void test_formatter_one_copy_is_not_shown() {
    om::mc::MsgMeta m;
    m.hops_known = true;
    m.hops       = 0;
    m.signal_dbm = -98;
    m.copies     = 1;    // S515 (Claude): copies = EXTRA copies, so one duplicate = heard twice
    char out[om::mc::kChatMetaCap];
    om::mc::chatMetaText(m, out, sizeof(out));
    CHECK_STR(out, "direct \xC2\xB7 -98 dBm \xC2\xB7 heard 2\xC3\x97");
}

void test_formatter_own_repeats_only() {
    om::mc::MsgMeta m;
    m.outgoing = true;
    m.copies   = 2;
    char out[om::mc::kChatMetaCap];
    om::mc::chatMetaText(m, out, sizeof(out));
    CHECK_STR(out, "repeated 2\xC3\x97");   // S524: our own line has no bytes
}

void test_formatter_own_one_echo_is_not_shown() {   // S515 (Claude): one echo IS shown now; name kept for the run list
    om::mc::MsgMeta m;
    m.outgoing = true;
    m.copies   = 1;
    char out[om::mc::kChatMetaCap];
    om::mc::chatMetaText(m, out, sizeof(out));
    CHECK_STR(out, "repeated 1\xC3\x97");
    m.copies = 0;   // no echo: nothing at all
    om::mc::chatMetaText(m, out, sizeof(out));
    CHECK_STR(out, "");
}

void test_formatter_own_restored_is_empty() {
    om::mc::MsgMeta m;
    m.outgoing = true;   // signal and echoes are not in the L2 record
    char out[om::mc::kChatMetaCap];
    om::mc::chatMetaText(m, out, sizeof(out));
    CHECK_STR(out, "");
}

// S524: the one conversion from the SX126x stats this device delivers, branch by branch and at the edges.
void test_signal_from_raw_branches() {
    // The misread: both documented fields 0, the SNR byte is the signal RSSI in whole dBm.
    CHECK_EQ(om::mc::signalDbmFromRaw(0, (int8_t)-37, 0), -37);
    CHECK_EQ(om::mc::signalDbmFromRaw(0, (int8_t)-112, 0), -112);
    CHECK_EQ(om::mc::signalDbmFromRaw(0, (int8_t)-20, 0), -20);    // upper edge, inclusive
    CHECK_EQ(om::mc::signalDbmFromRaw(0, (int8_t)-128, 0), -128);  // int8_t's lower edge (the -130 bound is wider)
    CHECK_EQ(om::mc::signalDbmFromRaw(0, (int8_t)-19, 0), 0);      // out of range -> unknown
    CHECK_EQ(om::mc::signalDbmFromRaw(0, (int8_t)5, 0), 0);        // a positive "SNR" is not a signal
    // A future, fixed driver: the documented signal field, -raw/2.
    CHECK_EQ(om::mc::signalDbmFromRaw(0, (int8_t)-5, 196), -98);
    CHECK_EQ(om::mc::signalDbmFromRaw(0, (int8_t)-5, 255), -127);
    CHECK_EQ(om::mc::signalDbmFromRaw(0, (int8_t)-5, 1), 0);       // -0.5 truncates to 0 = unknown
    // A non-zero documented RSSI means this is not the misread; no signal field -> unknown.
    CHECK_EQ(om::mc::signalDbmFromRaw(120, (int8_t)-98, 0), 0);
}

// S525: every UI label of OUR OWN receive SNR now goes through these two helpers. The armed comparison is the
// last pair: the old Nodes row printed "%.1f dB" of snr_x10/10 (the misread), the new one prints dBm.
void test_own_signal_label() {
    char out[16];
    om::mc::signalText(out, sizeof(out), -37);
    CHECK_STR(out, "-37 dBm");
    om::mc::signalText(out, sizeof(out), -112);
    CHECK_STR(out, "-112 dBm");
    om::mc::signalText(out, sizeof(out), 0);
    CHECK_STR(out, "");                       // unknown: a UI writes nothing
    // S527 rB: the DISPLAY label makes the vendor C6's zero honest, and leaves every other value alone.
    om::mc::signalReadingText(out, sizeof(out), 0);
    CHECK_STR(out, "no reading");
    om::mc::signalReadingText(out, sizeof(out), -87);
    CHECK_STR(out, "-87 dBm");

    // The stored Contact field on this device: snr_x10 = (raw/4)*10, so -37 dBm was stored as -90 and recovers
    // as -36 dBm (within 0..3 dB, never the old "-9.0 dB").
    CHECK_EQ(om::mc::signalDbmFromSnrX10(-90), -36);
    CHECK_EQ(om::mc::signalDbmFromSnrX10(-280), -112);   // a multiple of 4 dB recovers exactly
    CHECK_EQ(om::mc::signalDbmFromSnrX10(0), 0);         // never heard with stats -> unknown

    // ARMED: the same raw byte through the OLD display path vs the new one.
    const int8_t raw = -37;
    const int snr_x10 = ((int)raw / 4) * 10;
    char old_text[16];
    snprintf(old_text, sizeof(old_text), "%.1f dB", snr_x10 / 10.0f);
    const int signal = om::mc::signalDbmFromRaw(0, raw, 0);
    om::mc::signalText(out, sizeof(out), signal);
    CHECK_STR(old_text, "-9.0 dB");           // got (v92 "SNR"): the misread number
    CHECK_STR(out, "-37 dBm");                // want: the signal
}

void test_clip_never_reaches_the_age_column() {
    // A realistic incoming line: sender at 76 px, 40 px wide, age column starting at 700.
    const int x     = om::mc::metaIncomingX(76, 40);
    const int max_w = om::mc::metaIncomingMaxW(76, 40, 700);
    CHECK_EQ(x, 76 + 40 + om::mc::kChatMetaGap);
    CHECK(max_w > 0);
    CHECK(x + max_w <= 700 - om::mc::kChatMetaGap);   // the clip's right edge stops short of the age

    // A sender so long that nothing honest fits: the formatter gets no pixels, not an overlap.
    CHECK_EQ(om::mc::metaIncomingMaxW(76, 640, 700), 0);
}

void test_clip_never_overlaps_you() {
    // Our own line: body 76..736, "you" is 30 px wide, right-aligned at 736.
    const int right = om::mc::metaOutgoingRight(736, 30);
    const int max_w = om::mc::metaOutgoingMaxW(76, 736, 30);
    CHECK(max_w > 0);
    CHECK(right + 30 + om::mc::kChatMetaGap <= 736);   // the meta ends left of "you"
    CHECK(right - max_w >= 76);                        // and never leaves the body column
}

// S525: the SIGNED_PLAIN author prefix (4 bytes) obeys pathHopLabel's honesty rule: a name only for exactly one
// full-key contact, otherwise the 8 lowercase hex digits.
void test_author_one_match_is_a_name() {
    om::mc::ContactStore s;
    const uint8_t        prefix[4] = {0x29, 0xac, 0xba, 0xe1};
    addContact(s, prefix, 4, "ANNA");
    char out[40];
    CHECK_EQ(om::mc::authorLabel(s, prefix, out, sizeof(out)), true);
    CHECK_STR(out, "ANNA");
}

void test_author_two_matches_is_hex() {
    om::mc::ContactStore s;
    const uint8_t        prefix[4] = {0x29, 0xac, 0xba, 0xe1};
    addContact(s, prefix, 4, "ANNA", 0);
    addContact(s, prefix, 4, "ANNA-2", 7);
    char out[40];
    CHECK_EQ(om::mc::authorLabel(s, prefix, out, sizeof(out)), false);
    CHECK_STR(out, "29acbae1");   // never a guess between two
}

void test_author_no_match_is_hex() {
    om::mc::ContactStore s;
    const uint8_t        prefix[4] = {0x29, 0xac, 0xba, 0xe1};
    char                 out[40];
    CHECK_EQ(om::mc::authorLabel(s, prefix, out, sizeof(out)), false);
    CHECK_STR(out, "29acbae1");
}

}  // namespace

int main() {
    test_resolver_unique_one_byte();
    test_resolver_unique_two_bytes();
    test_resolver_unique_three_bytes();
    test_resolver_two_matches_is_hex();
    test_resolver_no_match_is_hex();
    test_resolver_ignores_a_prefix_only_row();
    test_formatter_direct();
    test_formatter_direct_without_signal();
    test_formatter_n_hops_with_via_and_copies();
    test_formatter_one_hop_singular();
    test_formatter_n_hops_without_via();
    test_formatter_restored_old_record_is_empty();
    test_formatter_restored_new_record_keeps_hops_not_signal();
    test_formatter_one_copy_is_not_shown();
    test_formatter_own_repeats_only();
    test_formatter_own_one_echo_is_not_shown();
    test_signal_from_raw_branches();
    test_own_signal_label();
    test_formatter_own_restored_is_empty();
    test_clip_never_reaches_the_age_column();
    test_clip_never_overlaps_you();
    test_author_one_match_is_a_name();
    test_author_two_matches_is_hex();
    test_author_no_match_is_hex();

    printf("test_chat_meta: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
