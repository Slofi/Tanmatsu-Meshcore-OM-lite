// SPDX-License-Identifier: MIT
// Host tests for the store the screens read from (S502, step 4): contacts keyed by public key, a message ring
// with a drop rule, and the unread arithmetic. Real exit code: 0 = every check passed.
//
// These are the rules that would be expensive to discover on the glass: a repeat advert adding a second row, a
// ring that loses the newest instead of the oldest, or an unread count that goes to four billion because the
// ring dropped what was already read (the L2 shipped exactly that once).
#include <stdio.h>
#include <string.h>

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

void pubOf(uint8_t out[32], uint8_t fill) {
    memset(out, 0, 32);
    out[0] = fill;
    out[31] = (uint8_t)(fill ^ 0x5A);
}

void test_contact_upsert_by_key() {
    om::mc::ContactStore s;
    uint8_t             a[32], b[32];
    pubOf(a, 0x11);
    pubOf(b, 0x22);

    CHECK_EQ(om::mc::contactsUpsert(s, a, "ERA-3 (SI)", 1, 0, 1000, 5000, -71, 32), 0);
    CHECK_EQ(s.count, 1);
    CHECK_STR(s.c[0].name, "ERA-3 (SI)");
    CHECK_EQ(s.c[0].type, 1);
    CHECK_EQ(s.c[0].rssi, -71);
    CHECK_EQ(s.c[0].snr_x10, 32);

    // The same key again is the SAME node, refreshed — not a second row.
    CHECK_EQ(om::mc::contactsUpsert(s, a, "ERA-3 (SI)", 1, 4, 2000, 6000, -60, 75), 0);
    CHECK_EQ(s.count, 1);
    CHECK_EQ(s.c[0].path_len, 4);
    CHECK_EQ(s.c[0].heard_at, 6000u);
    CHECK_EQ(s.c[0].remote_ts, 2000u);
    CHECK_EQ(s.c[0].snr_x10, 75);

    CHECK_EQ(om::mc::contactsUpsert(s, b, "TNMT (SI)", 1, 0, 3000, 7000, -80, -15), 1);
    CHECK_EQ(s.count, 2);
    CHECK_EQ(om::mc::contactsFind(s, a), 0);
    CHECK_EQ(om::mc::contactsFind(s, b), 1);

    // An advert whose app_data carries no name must not erase the name we already know.
    CHECK_EQ(om::mc::contactsUpsert(s, b, "", 1, 0, 3100, 7100, -80, -15), 1);
    CHECK_STR(s.c[1].name, "TNMT (SI)");
}

void test_contact_store_limits() {
    om::mc::ContactStore s;
    uint8_t             pub[32];
    // S515/EST-463: the table is 2,000 rows now, so a one-byte seed would collide at 256. Spread the index over
    // the first two bytes instead (everything below stays byte-sized and unaffected).
    for (size_t i = 0; i < om::mc::kMaxContacts; i++) {
        pubOf(pub, (uint8_t)i);
        pub[1] = (uint8_t)(i >> 8);
        CHECK_EQ(om::mc::contactsUpsert(s, pub, "node", 1, 0, (uint32_t)i, (uint32_t)i, 0, 0), (long)i);
    }
    CHECK_EQ(s.count, om::mc::kMaxContacts);
    // Full: a NEW node is refused (and nothing is evicted), an EXISTING one still updates.
    pubOf(pub, 0xEE);
    pub[1] = 0x77;   // a key that is NOT one of the 2,000 (a one-byte seed would match row 238)
    pub[2] = 0xAA;
    CHECK_EQ(om::mc::contactsUpsert(s, pub, "late", 1, 0, 9, 9, 0, 0), -1);
    CHECK_EQ(s.count, om::mc::kMaxContacts);
    pubOf(pub, 3);
    CHECK_EQ(om::mc::contactsUpsert(s, pub, "renamed", 1, 0, 99, 99, 0, 0), 3);
    CHECK_STR(s.c[3].name, "renamed");
    // A long name is cut to fit, not overrun.
    char longname[80];
    memset(longname, 'x', sizeof(longname));
    longname[sizeof(longname) - 1] = '\0';
    pubOf(pub, 5);
    // S556 A-B1: the repeat advert must be NEWER than the stored timestamp (row 5 has remote_ts 5), or the
    // replay rule ignores it before the name is even looked at.
    om::mc::contactsUpsert(s, pub, longname, 1, 0, 6, 6, 0, 0);
    CHECK_EQ(strlen(s.c[5].name), om::mc::kNameBytes - 1);
}

void test_contact_order_and_counts() {
    om::mc::ContactStore s;
    uint8_t             pub[32];
    // Three nodes, deliberately inserted out of order.
    pubOf(pub, 1);
    om::mc::contactsUpsert(s, pub, "old", 1, 0, 0, 100, 0, 0);
    pubOf(pub, 2);
    om::mc::contactsUpsert(s, pub, "newest", 1, 0, 0, 300, 0, 0);
    pubOf(pub, 3);
    om::mc::contactsUpsert(s, pub, "fav-old", 2, 0, 0, 50, 0, 0);
    s.c[2].favourite = true;

    static int order[om::mc::kMaxContacts];   // 2,000 ints: never a task stack frame (S515/EST-463)
    size_t n = om::mc::contactsOrder(s, order, om::mc::kMaxContacts);
    CHECK_EQ(n, 3);
    // Favourites first even when older, then newest heard.
    CHECK_EQ(order[0], 2);
    CHECK_EQ(order[1], 1);
    CHECK_EQ(order[2], 0);
    // A short buffer is honoured, not overrun.
    int two[2];
    CHECK_EQ(om::mc::contactsOrder(s, two, 2), 2);
    CHECK_EQ(two[0], 2);

    // "in the last hour" is inclusive of the boundary, and a node heard "in the future" is not counted.
    CHECK_EQ(om::mc::contactsHeardWithin(s, 1000, 700), 1);    // the node heard at 300 is exactly 700 ago
    CHECK_EQ(om::mc::contactsHeardWithin(s, 1000, 699), 0);
    CHECK_EQ(om::mc::contactsHeardWithin(s, 1000, 1000), 3);
    CHECK_EQ(om::mc::contactsHeardWithin(s, 40, 3600), 0);
}

om::mc::Message msg(uint8_t ch, const char* sender, const char* text, uint32_t local_ts) {
    om::mc::Message m;
    m.channel  = ch;
    m.outgoing = false;
    snprintf(m.sender, sizeof(m.sender), "%s", sender);
    snprintf(m.text, sizeof(m.text), "%s", text);
    m.ts       = local_ts;
    m.local_ts = local_ts;
    return m;
}

void test_message_ring_drops_the_oldest() {
    om::mc::MessageRing r;
    char               text[16];
    for (size_t i = 0; i < om::mc::kMaxMessages; i++) {
        snprintf(text, sizeof(text), "m%u", (unsigned)i);
        om::mc::messagesPush(r, msg(0, "n", text, (uint32_t)i));
    }
    CHECK_EQ(r.count, om::mc::kMaxMessages);
    CHECK_STR(om::mc::messagesAt(r, 0)->text, "m0");

    snprintf(text, sizeof(text), "last");
    om::mc::messagesPush(r, msg(0, "n", text, 999));
    CHECK_EQ(r.count, om::mc::kMaxMessages);
    CHECK_STR(om::mc::messagesAt(r, 0)->text, "m1");              // the oldest went
    CHECK_STR(om::mc::messagesAt(r, om::mc::kMaxMessages - 1)->text, "last");
    CHECK(om::mc::messagesAt(r, om::mc::kMaxMessages) == nullptr);
}

void test_per_channel_and_unread() {
    om::mc::MessageRing r;
    om::mc::ReadState   rs;
    om::mc::messagesPush(r, msg(0, "A", "one", 10));
    om::mc::messagesPush(r, msg(1, "B", "other", 11));
    om::mc::messagesPush(r, msg(0, "C", "two", 12));

    CHECK_EQ(om::mc::messagesCountForChannel(r, 0), 2);
    CHECK_EQ(om::mc::messagesCountForChannel(r, 1), 1);
    CHECK_EQ(om::mc::messagesCountForChannel(r, 5), 0);

    int idx[8];
    CHECK_EQ(om::mc::messagesForChannel(r, 0, idx, 8), 2);
    CHECK_EQ(idx[0], 0);
    CHECK_EQ(idx[1], 2);

    CHECK_EQ(om::mc::unreadForChannel(r, rs, 0), 2);   // nothing read yet
    om::mc::markChannelRead(r, rs, 0);
    CHECK_EQ(om::mc::unreadForChannel(r, rs, 0), 0);
    om::mc::messagesPush(r, msg(0, "D", "three", 13));
    CHECK_EQ(om::mc::unreadForChannel(r, rs, 0), 1);

    // The summary is the NEWEST message of that channel, even when another channel is newer overall.
    om::mc::ChannelSummary sum = om::mc::channelSummary(r, 1);
    CHECK_EQ(sum.has, true);
    CHECK_STR(sum.sender, "B");
    CHECK_STR(sum.text, "other");
    CHECK_EQ(sum.ts, 11u);
    sum = om::mc::channelSummary(r, 7);
    CHECK_EQ(sum.has, false);

    // Ring overflow must not turn "read" into a huge unread count: seen > have reads as 0.
    om::mc::MessageRing small;
    om::mc::ReadState   rs2;
    for (size_t i = 0; i < om::mc::kMaxMessages; i++) om::mc::messagesPush(small, msg(0, "n", "x", (uint32_t)i));
    om::mc::markChannelRead(small, rs2, 0);
    CHECK_EQ(rs2.seen[0], om::mc::kMaxMessages);   // ids 1..64 pushed, so the highest seen is 64
    // Now let the ring drop five of what was "seen".
    for (int i = 0; i < 5; i++) om::mc::messagesPush(small, msg(0, "n", "y", (uint32_t)(100 + i)));
    CHECK_EQ(om::mc::messagesCountForChannel(small, 0), om::mc::kMaxMessages);
    CHECK_EQ(om::mc::unreadForChannel(small, rs2, 0), 5);   // the five new ones, even though the count is flat
    om::mc::markChannelRead(small, rs2, 0);
    CHECK_EQ(om::mc::unreadForChannel(small, rs2, 0), 0);
}

void test_ages() {
    char out[16];
    const uint32_t now = 1000000;
    om::mc::formatAge(now, 0, out, sizeof(out));
    CHECK_STR(out, "-");
    om::mc::formatAge(now, now + 5, out, sizeof(out));      // a peer's clock ahead of ours
    CHECK_STR(out, "now");
    om::mc::formatAge(now, now - 59, out, sizeof(out));
    CHECK_STR(out, "now");
    om::mc::formatAge(now, now - 60, out, sizeof(out));
    CHECK_STR(out, "1m");
    om::mc::formatAge(now, now - 3599, out, sizeof(out));
    CHECK_STR(out, "59m");
    om::mc::formatAge(now, now - 3600, out, sizeof(out));
    CHECK_STR(out, "1h");
    om::mc::formatAge(now, now - 86399, out, sizeof(out));
    CHECK_STR(out, "23h");
    om::mc::formatAge(now, now - 86400, out, sizeof(out));
    CHECK_STR(out, "1d");
    om::mc::formatAge(now, now + 100, out, 4);              // a tiny buffer must not overrun
    CHECK_EQ(strlen(out) < 4, true);
}

// S516/EST-472 item 9 (known fix A): "Delete everywhere" removes the NODE, never the thread. The store after the
// delete has no row for the peer, while the ring still holds its messages — the chat list must keep the thread and
// name it from its own last message, or from the short key when the message carries no name.
void test_orphan_dm_thread_stays_listed() {
    om::mc::ContactStore s;
    uint8_t             a[32];
    pubOf(a, 0x21);
    CHECK(om::mc::contactsUpsert(s, a, "Alpha", 1, 0, 0, 100, -70, 30) == 0);

    om::mc::DmRing r;
    uint8_t        gone[32];
    pubOf(gone, 0x7A);
    om::mc::DmMessage m;
    memcpy(m.peer_pub, gone, 32);
    snprintf(m.peer_name, sizeof(m.peer_name), "Gamma");
    snprintf(m.text, sizeof(m.text), "still here");
    m.local_ts = 500;
    m.log_id   = 3;
    om::mc::dmPush(r, m);

    // The node is GONE from the table (this is the post-"Delete everywhere" state).
    CHECK(om::mc::contactsFind(s, gone) < 0);
    om::mc::DmSummary sums[4];
    CHECK_EQ(om::mc::dmThreadSummaries(r, s, sums, 4), 1);   // the thread is STILL LISTED
    CHECK(sums[0].has);
    CHECK_EQ(sums[0].contact, -1);
    CHECK_STR(sums[0].name, "Gamma");                        // named from its own last message
    CHECK_STR(sums[0].text, "still here");
    CHECK_EQ(sums[0].ts, 500u);
    // …and the summary's own struct owns that name, not the ring: a later ring change cannot dangle it.
    CHECK(sums[0].name != m.peer_name || strcmp(sums[0].name, "Gamma") == 0);

    // A thread whose message carries NO name (an outgoing-only restored thread, or a peer deleted before its
    // advert): the short key — the same 8 hex the dm-<8hex>.log file name carries — is the honest label.
    om::mc::DmRing r2;
    uint8_t        anon[32];
    pubOf(anon, 0x88);
    om::mc::DmMessage n;
    memcpy(n.peer_pub, anon, 32);
    n.peer_name[0] = '\0';
    snprintf(n.text, sizeof(n.text), "hi");
    om::mc::dmPush(r2, n);
    om::mc::DmSummary s2[2];
    CHECK_EQ(om::mc::dmThreadSummaries(r2, s, s2, 2), 1);
    CHECK_STR(s2[0].name, "88000000");   // pub[0..3] of pubOf(0x88): 88 00 00 00
    CHECK_EQ(s2[0].contact, -1);
    // S516 (Claude, review): a COPY of a short-key summary owns its name. Copy it, overwrite the source's buffer:
    // the copy must still read the key (a memberwise copy pointed `name` into the source, a dead temporary in
    // dmThreadSummaries' `out[n++] = dmSummaryForPeer(...)`).
    om::mc::DmSummary src = om::mc::dmSummaryForPeer(r2, s, anon);
    om::mc::DmSummary cp(src);
    om::mc::DmSummary as;
    as = src;
    memset(src.short_name, 'X', sizeof(src.short_name) - 1);
    CHECK_STR(cp.name, "88000000");
    CHECK_STR(as.name, "88000000");
    CHECK(cp.name == cp.short_name);
}

// S513/EST-434: per-contact DM threads. The ring is shared, the threads are views, and unread is counted from
// each contact's own seen point — marking one thread read must not clear another.
void test_dm_threads_and_unread() {
    om::mc::ContactStore s;
    uint8_t             a[32], b[32];
    pubOf(a, 0x21);
    pubOf(b, 0x42);
    CHECK(om::mc::contactsUpsert(s, a, "Alpha", 1, 0, 0, 100, -70, 30) == 0);
    CHECK(om::mc::contactsUpsert(s, b, "Beta", 1, 0, 0, 90, -80, 10) == 1);

    om::mc::DmRing r;
    auto push = [&](const uint8_t* pub, const char* text, uint32_t local_ts, uint32_t log_id) {
        om::mc::DmMessage m;
        memcpy(m.peer_pub, pub, 32);
        snprintf(m.peer_name, sizeof(m.peer_name), "%s", pub == a ? "Alpha" : "Beta");
        snprintf(m.text, sizeof(m.text), "%s", text);
        m.local_ts = local_ts;
        m.log_id   = log_id;
        return om::mc::dmPush(r, m);
    };
    CHECK_EQ(push(a, "one", 10, 1), 1);
    CHECK_EQ(push(a, "two", 20, 2), 2);
    CHECK_EQ(push(b, "hello", 15, 1), 3);

    int idx[8];
    CHECK_EQ(om::mc::dmForPeer(r, a, idx, 8), 2);
    CHECK_EQ(idx[0], 0);
    CHECK_EQ(idx[1], 1);

    // A peer NOT in the contact table has no seen point yet: answer 0 rather than invent one.
    uint8_t stranger[32];
    pubOf(stranger, 0x77);
    CHECK_EQ(om::mc::dmUnreadForPeer(r, s, stranger), 0);
    CHECK_EQ(om::mc::dmUnreadForPeer(r, s, a), 2);
    CHECK_EQ(om::mc::dmUnreadForPeer(r, s, b), 1);

    // Seen points are per contact: reading Alpha leaves Beta untouched, and a later message is unread again.
    om::mc::dmMarkPeerRead(r, s, a);
    CHECK_EQ(om::mc::dmUnreadForPeer(r, s, a), 0);
    CHECK_EQ(om::mc::dmUnreadForPeer(r, s, b), 1);
    CHECK_EQ(push(a, "three", 30, 3), 4);
    CHECK_EQ(om::mc::dmUnreadForPeer(r, s, a), 1);

    // The DM column: newest thread first, with its name, preview and unread count.
    om::mc::DmSummary sums[4];
    CHECK_EQ(om::mc::dmThreadSummaries(r, s, sums, 4), 2);
    CHECK_STR(sums[0].name, "Alpha");
    CHECK_STR(sums[0].text, "three");
    CHECK_EQ(sums[0].unread, 1);
    CHECK_STR(sums[1].name, "Beta");
    CHECK_STR(sums[1].text, "hello");
    CHECK_EQ(sums[1].unread, 1);

    CHECK_EQ(om::mc::dmNewestLogId(r, a), 3);
    CHECK_EQ(om::mc::dmNewestLogId(r, b), 1);

    // S524: Beta's own 64 cap. Alpha's 3 messages stay untouched; Beta keeps its newest 64 fillers (its own
    // "hello" is the first to go, not Alpha's lines).
    for (size_t i = 0; i < om::mc::kMaxDms; i++) push(b, "filler", 100 + (uint32_t)i, 100 + (uint32_t)i);
    CHECK_EQ(r.count, 3 + om::mc::kMaxDms);
    CHECK_EQ(om::mc::dmForPeer(r, a, idx, 8), 3);
    int bidx[om::mc::kMaxDms];
    CHECK_EQ(om::mc::dmForPeer(r, b, bidx, om::mc::kMaxDms), om::mc::kMaxDms);
    CHECK_EQ(om::mc::dmAt(r, (size_t)bidx[0])->local_ts, 100);
    CHECK_EQ(om::mc::dmAt(r, (size_t)bidx[om::mc::kMaxDms - 1])->local_ts,
             100 + (uint32_t)om::mc::kMaxDms - 1);
}

// S524: ONE pool, but each channel keeps its OWN newest 64. The old shared ring pushed channel 0 out when
// channel 1 was busy; this is the bug the ticket describes, pinned.
void test_channels_keep_their_own_64() {
    om::mc::MessageRing r;
    char               text[24];
    for (int i = 0; i < 13; i++) {
        snprintf(text, sizeof(text), "c0-%d", i);
        om::mc::messagesPush(r, msg(0, "n", text, (uint32_t)i));
    }
    for (int i = 0; i < 200; i++) {
        snprintf(text, sizeof(text), "c1-%d", i);
        om::mc::messagesPush(r, msg(1, "n", text, (uint32_t)(1000 + i)));
    }
    CHECK_EQ(om::mc::messagesCountForChannel(r, 0), 13);   // channel 0 was NOT pushed out
    CHECK_EQ(om::mc::messagesCountForChannel(r, 1), om::mc::kMaxMessages);

    int idx[om::mc::kMaxMessages];
    const size_t n0 = om::mc::messagesForChannel(r, 0, idx, om::mc::kMaxMessages);
    CHECK_EQ(n0, 13);
    CHECK_STR(om::mc::messagesAt(r, (size_t)idx[0])->text, "c0-0");
    CHECK_STR(om::mc::messagesAt(r, (size_t)idx[12])->text, "c0-12");
    const size_t n1 = om::mc::messagesForChannel(r, 1, idx, om::mc::kMaxMessages);
    CHECK_EQ(n1, om::mc::kMaxMessages);
    CHECK_STR(om::mc::messagesAt(r, (size_t)idx[0])->text, "c1-136");   // newest 64, oldest first
    CHECK_STR(om::mc::messagesAt(r, (size_t)idx[63])->text, "c1-199");
}

void test_one_channel_keeps_its_newest_64_in_order() {
    om::mc::MessageRing r;
    char               text[24];
    for (int i = 0; i < 70; i++) {
        snprintf(text, sizeof(text), "m%d", i);
        om::mc::messagesPush(r, msg(0, "n", text, (uint32_t)i));
    }
    CHECK_EQ(r.count, om::mc::kMaxMessages);
    int idx[om::mc::kMaxMessages];
    CHECK_EQ(om::mc::messagesForChannel(r, 0, idx, om::mc::kMaxMessages), om::mc::kMaxMessages);
    for (int i = 0; i < 64; i++) {
        char want[8];
        snprintf(want, sizeof(want), "m%d", i + 6);
        CHECK_STR(om::mc::messagesAt(r, (size_t)idx[i])->text, want);
    }
}

// S524: nine threads of 64 into a 512 pool, with a small thread in between. No thread exceeds 64, the pool never
// exceeds 512, the small thread keeps every line, and the biggest threads lose their oldest.
void test_dm_pool_per_thread_eviction() {
    om::mc::DmRing r;
    uint8_t        p[9][32];
    for (int t = 0; t < 9; t++) pubOf(p[t], (uint8_t)(0x10 + t));

    auto push = [&](const uint8_t* pub, const char* text, uint32_t ts) {
        om::mc::DmMessage m;
        memcpy(m.peer_pub, pub, 32);
        snprintf(m.text, sizeof(m.text), "%s", text);
        m.local_ts = ts;
        om::mc::dmPush(r, m);
        CHECK(r.count <= om::mc::kDmPool);
    };

    // Eight big threads fill the pool exactly.
    char text[24];
    for (int t = 0; t < 8; t++)
        for (int i = 0; i < 64; i++) {
            snprintf(text, sizeof(text), "t%d-%d", t, i);
            push(p[t], text, (uint32_t)(t * 1000 + i));
        }
    CHECK_EQ(r.count, om::mc::kDmPool);

    // A small thread pushed between the big ones: it must survive the pressure that follows (it is never the
    // chat that holds the most, so nothing in it is ever evicted).
    uint8_t small[32];
    pubOf(small, 0xEE);
    for (int i = 0; i < 3; i++) {
        snprintf(text, sizeof(text), "tiny-%d", i);
        push(small, text, 9000u + (uint32_t)i);
    }

    // The ninth big thread: pushing its 64 forces the older big threads to give up their oldest lines.
    for (int i = 0; i < 64; i++) {
        snprintf(text, sizeof(text), "t8-%d", i);
        push(p[8], text, 10000u + (uint32_t)i);
    }

    int idx[om::mc::kMaxDms];
    for (int t = 0; t < 9; t++) {
        const size_t n = om::mc::dmForPeer(r, p[t], idx, om::mc::kMaxDms);
        CHECK(n <= om::mc::kMaxDms);   // no thread ever exceeds its own 64
    }
    // The first big thread lost its oldest line to the pressure from the later chats.
    CHECK_EQ(om::mc::dmForPeer(r, p[0], idx, om::mc::kMaxDms) < om::mc::kMaxDms, true);
    CHECK(strcmp(om::mc::dmAt(r, (size_t)idx[0])->text, "t0-0") != 0);
    // The ninth thread became the biggest, so the pool rule (not its own cap) dropped its oldest lines: it still
    // never exceeds 64, and the oldest "t8-0" is gone.
    CHECK_EQ(om::mc::dmForPeer(r, p[8], idx, om::mc::kMaxDms) <= om::mc::kMaxDms, true);
    CHECK(strcmp(om::mc::dmAt(r, (size_t)idx[0])->text, "t8-0") != 0);
    const size_t small_n = om::mc::dmForPeer(r, small, idx, om::mc::kMaxDms);
    CHECK_EQ(small_n, 3);
    CHECK_STR(om::mc::dmAt(r, (size_t)idx[0])->text, "tiny-0");
    CHECK_STR(om::mc::dmAt(r, (size_t)idx[2])->text, "tiny-2");
    CHECK(r.count <= om::mc::kDmPool);
}

// S524, part B: delete ONE conversation. The right thread goes, other threads keep their order, the contact's log
// ids reset, the summaries stop listing it, unread is 0 — and an empty/unknown delete changes nothing.
void test_dm_delete_peer() {
    om::mc::ContactStore s;
    uint8_t             a[32], b[32];
    pubOf(a, 0x41);
    pubOf(b, 0x42);
    CHECK(om::mc::contactsUpsert(s, a, "Alpha", 1, 0, 0, 100, -70, 30) == 0);
    CHECK(om::mc::contactsUpsert(s, b, "Beta", 1, 0, 0, 100, -70, 30) == 1);
    om::mc::DmRing r;
    auto push = [&](const uint8_t* pub, const char* text, uint32_t ts, uint32_t log_id) {
        om::mc::DmMessage m;
        memcpy(m.peer_pub, pub, 32);
        snprintf(m.peer_name, sizeof(m.peer_name), "%s", pub == a ? "Alpha" : "Beta");
        snprintf(m.text, sizeof(m.text), "%s", text);
        m.local_ts = ts;
        m.log_id   = log_id;
        return om::mc::dmPush(r, m);
    };
    push(a, "a1", 10, 1);
    push(b, "b1", 11, 1);
    push(a, "a2", 12, 2);
    push(b, "b2", 13, 2);
    push(a, "a3", 14, 3);
    // Alpha has seen only the first line; its file ids are mid-thread.
    s.c[0].dm_seen     = 1;
    s.c[0].dm_seen_log = 7;
    s.c[0].dm_log_next = 8;
    CHECK_EQ(om::mc::dmUnreadForPeer(r, s, a), 2);

    CHECK_EQ(om::mc::dmDeletePeer(r, s, a), 3);   // the whole thread, not one line
    CHECK_EQ(r.count, 2);
    int idx[8];
    CHECK_EQ(om::mc::dmForPeer(r, a, idx, 8), 0);
    CHECK_EQ(om::mc::dmForPeer(r, b, idx, 8), 2);
    CHECK_STR(om::mc::dmAt(r, (size_t)idx[0])->text, "b1");   // Beta's order is untouched
    CHECK_STR(om::mc::dmAt(r, (size_t)idx[1])->text, "b2");
    // The contact row stays (the node is NOT deleted), with its per-file ids reset.
    CHECK_EQ(om::mc::contactsFind(s, a), 0);
    CHECK_EQ(s.c[0].dm_seen, 0u);
    CHECK_EQ(s.c[0].dm_seen_log, 0u);
    CHECK_EQ(s.c[0].dm_log_next, 1u);
    CHECK_EQ(om::mc::dmUnreadForPeer(r, s, a), 0u);
    CHECK_EQ(om::mc::dmUnreadForPeer(r, s, b), 2u);   // Beta's unread is untouched
    om::mc::DmSummary sums[4];
    CHECK_EQ(om::mc::dmThreadSummaries(r, s, sums, 4), 1);
    CHECK_STR(sums[0].name, "Beta");

    // Empty thread and an unknown key: 0 messages and nothing changed.
    CHECK_EQ(om::mc::dmDeletePeer(r, s, a), 0);
    uint8_t unknown[32];
    pubOf(unknown, 0x77);
    CHECK_EQ(om::mc::dmDeletePeer(r, s, unknown), 0);
    CHECK_EQ(s.c[0].dm_seen, 0u);       // still the post-delete values
    CHECK_EQ(r.count, 2);
}

// S524, part B: a prefix-only restored thread is its own thread (dmForPeer's exact grouping), so deleting a full
// key that merely SHARES the first four bytes must not touch it.
void test_dm_delete_keeps_prefix_only_thread() {
    om::mc::DmRing r;
    uint8_t        prefix[32] = {0};
    uint8_t        full[32]   = {0};
    prefix[0] = 0x5A;
    full[0]   = 0x5A;
    full[4]   = 0x11;   // a real key has bytes past the 4-byte file-name prefix
    full[31]  = 0x22;
    om::mc::DmMessage m;
    memcpy(m.peer_pub, prefix, 32);
    snprintf(m.text, sizeof(m.text), "restored");
    om::mc::dmPush(r, m);
    m = om::mc::DmMessage{};
    memcpy(m.peer_pub, full, 32);
    snprintf(m.text, sizeof(m.text), "live");
    om::mc::dmPush(r, m);

    om::mc::ContactStore s;
    CHECK_EQ(om::mc::dmDeletePeer(r, s, full), 1);
    int idx[4];
    CHECK_EQ(om::mc::dmForPeer(r, prefix, idx, 4), 1);
    CHECK_STR(om::mc::dmAt(r, (size_t)idx[0])->text, "restored");
}

// S524 r2: the merged-thread cap. A prefix-only restored thread (40 lines) and newer live messages from the same
// peer under its FULL key (40 lines) become ONE thread at rebind. dmForPeer() is oldest first and the view caps at
// 64, so the trim is what keeps the NEWEST 64 on screen. Other threads keep their order through the compaction.
void test_dm_rebind_merge_keeps_newest_64() {
    om::mc::DmRing r;
    uint8_t        prefix[32] = {0};
    uint8_t        full[32]   = {0};
    uint8_t        other[32];
    prefix[0] = 0x6B;
    prefix[1] = 0x02;
    prefix[2] = 0x7D;
    prefix[3] = 0x44;
    memcpy(full, prefix, 4);
    full[4]  = 0x19;   // a real key has bytes past the 4-byte file-name prefix
    full[31] = 0xC7;
    pubOf(other, 0x91);

    auto push = [&](const uint8_t* pub, const char* text) {
        om::mc::DmMessage m;
        memcpy(m.peer_pub, pub, 32);
        snprintf(m.text, sizeof(m.text), "%s", text);
        om::mc::dmPush(r, m);
    };
    char text[16];

    // Order in the pool: other o0,o1, then the restored thread's 40, then other o2,o3, then 40 live full-key ones.
    push(other, "o0");
    push(other, "o1");
    for (int i = 0; i < 40; i++) {
        snprintf(text, sizeof(text), "p%d", i);
        push(prefix, text);
    }
    push(other, "o2");
    push(other, "o3");
    for (int i = 0; i < 40; i++) {
        snprintf(text, sizeof(text), "f%d", i);
        push(full, text);
    }
    CHECK_EQ(r.count, 84);

    // Exactly what rebindRestoredDmPeer() does to the ring: the prefix-only lines take the full key.
    for (size_t j = 0; j < r.count; j++) {
        om::mc::DmMessage* m = om::mc::dmAt(r, j);
        if (om::mc::contactKeyIncomplete(m->peer_pub) && memcmp(m->peer_pub, full, 4) == 0) {
            memcpy(m->peer_pub, full, 32);
        }
    }

    int idx[om::mc::kMaxDms];
    int all[2 * om::mc::kMaxDms];
    CHECK_EQ(om::mc::dmForPeer(r, full, all, 2 * om::mc::kMaxDms), 80);   // merged: 80, twice the per-view cap
    // The view asks for 64 and is oldest first, so before the trim it shows p0..f23 and hides f24..f39.
    CHECK_EQ(om::mc::dmForPeer(r, full, idx, om::mc::kMaxDms), 64);
    CHECK_STR(om::mc::dmAt(r, (size_t)idx[0])->text, "p0");

    // The trim: the 16 oldest lines of the thread go, the rest of the pool is untouched.
    CHECK_EQ(om::mc::dmTrimPeer(r, full, om::mc::kMaxDms), 16);
    CHECK_EQ(r.count, 68);

    const size_t n = om::mc::dmForPeer(r, full, idx, om::mc::kMaxDms);
    CHECK_EQ(n, om::mc::kMaxDms);   // the view shows a full 64, and they are the NEWEST 64
    for (size_t i = 0; i < 24; i++) {
        snprintf(text, sizeof(text), "p%d", (int)i + 16);
        CHECK_STR(om::mc::dmAt(r, (size_t)idx[i])->text, text);
    }
    for (size_t i = 24; i < om::mc::kMaxDms; i++) {
        snprintf(text, sizeof(text), "f%d", (int)(i - 24));
        CHECK_STR(om::mc::dmAt(r, (size_t)idx[i])->text, text);
    }

    // The other thread survives in its own order, including the lines that sat between the two groups.
    const size_t on = om::mc::dmForPeer(r, other, idx, 4);
    CHECK_EQ(on, 4);
    CHECK_STR(om::mc::dmAt(r, (size_t)idx[0])->text, "o0");
    CHECK_STR(om::mc::dmAt(r, (size_t)idx[1])->text, "o1");
    CHECK_STR(om::mc::dmAt(r, (size_t)idx[2])->text, "o2");
    CHECK_STR(om::mc::dmAt(r, (size_t)idx[3])->text, "o3");

    // A thread already within the cap is left alone.
    CHECK_EQ(om::mc::dmTrimPeer(r, full, om::mc::kMaxDms), 0);
    CHECK_EQ(r.count, 68);
}

}  // namespace

// S516 (Claude; Filip: "when I send a MSG, the 'new MSG' icon and the LED3 are triggered if I switch the page
// right after I send it"): our OWN messages never count as unread, on a channel or in a DM thread.
void test_own_messages_never_unread() {
    om::mc::MessageRing r;
    om::mc::ReadState   rs;
    om::mc::Message     mine;
    mine.channel  = 0;
    mine.outgoing = true;
    snprintf(mine.text, sizeof(mine.text), "sent by us");
    om::mc::messagesPush(r, mine);
    CHECK_EQ(om::mc::unreadForChannel(r, rs, 0), 0u);
    om::mc::Message theirs;
    theirs.channel = 0;
    snprintf(theirs.text, sizeof(theirs.text), "from a peer");
    om::mc::messagesPush(r, theirs);
    CHECK_EQ(om::mc::unreadForChannel(r, rs, 0), 1u);

    om::mc::ContactStore s;
    uint8_t              a[32];
    pubOf(a, 0x31);
    CHECK(om::mc::contactsUpsert(s, a, "Peer", 1, 0, 0, 100, -70, 30) == 0);
    om::mc::DmRing    d;
    om::mc::DmMessage out;
    memcpy(out.peer_pub, a, 32);
    out.outgoing = true;
    snprintf(out.text, sizeof(out.text), "our DM");
    om::mc::dmPush(d, out);
    CHECK_EQ(om::mc::dmUnreadForPeer(d, s, a), 0u);
    om::mc::DmMessage in;
    memcpy(in.peer_pub, a, 32);
    snprintf(in.text, sizeof(in.text), "their DM");
    om::mc::dmPush(d, in);
    CHECK_EQ(om::mc::dmUnreadForPeer(d, s, a), 1u);
}

int main() {
    test_contact_upsert_by_key();
    test_contact_store_limits();
    test_contact_order_and_counts();
    test_message_ring_drops_the_oldest();
    test_per_channel_and_unread();
    test_channels_keep_their_own_64();
    test_one_channel_keeps_its_newest_64_in_order();
    test_dm_threads_and_unread();
    test_dm_pool_per_thread_eviction();
    test_dm_delete_peer();
    test_dm_delete_keeps_prefix_only_thread();
    test_dm_rebind_merge_keeps_newest_64();
    test_orphan_dm_thread_stays_listed();
    test_own_messages_never_unread();
    test_ages();

    printf("S524 sizes: Message %u B x %u = %u B; DmMessage %u B x %u = %u B; total %u B\n",
           (unsigned)sizeof(om::mc::Message), (unsigned)om::mc::kMessagePool,
           (unsigned)(sizeof(om::mc::Message) * om::mc::kMessagePool),
           (unsigned)sizeof(om::mc::DmMessage), (unsigned)om::mc::kDmPool,
           (unsigned)(sizeof(om::mc::DmMessage) * om::mc::kDmPool),
           (unsigned)(sizeof(om::mc::Message) * om::mc::kMessagePool +
                      sizeof(om::mc::DmMessage) * om::mc::kDmPool));
    printf("\n%d checks, %d failure(s)\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
