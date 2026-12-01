// SPDX-License-Identifier: MIT
// S530 round P's host tests: the scan fixes that are decidable without the glass.
//
// Every check either compares the NEW production code with the v129 algorithm copied VERBATIM below
// (wrap, clip, frozen order, unread/summaries) or pins a property the old code did not have (the
// prefix-sum font offsets, the wrap cache, O(L) visit counts, focus-by-key, the seen-point floor).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <string>
#include <vector>

#include "chat_layout.h"
#include "chat_wrap_cache.h"
#include "font_offsets.h"
#include "mc_store.h"
#include "nodes_fresh.h"
#include "rptr_model.h"
#include "seen_persist.h"
#include "text_clip.h"
#include "unread_cache.h"

namespace {

int g_checks   = 0;
int g_failures = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) {                                                       \
            printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);           \
            ++g_failures;                                                    \
        }                                                                    \
    } while (0)

#define CHECK_EQ(got, want)                                                                     \
    do {                                                                                        \
        ++g_checks;                                                                             \
        const long g_ = static_cast<long>(got);                                                 \
        const long w_ = static_cast<long>(want);                                                \
        if (g_ != w_) {                                                                         \
            printf("FAIL %s:%d  %s == %s (got %ld, want %ld)\n", __FILE__, __LINE__, #got,      \
                   #want, g_, w_);                                                              \
            ++g_failures;                                                                       \
        }                                                                                       \
    } while (0)

// ------------------------------------------------------------------------------------ P1 font offsets

uint32_t be32(const uint8_t* p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

uint32_t oldBitmapOffset(const uint8_t* data, uint32_t mid) {
    uint32_t off = 0;
    for (uint32_t i = 0; i < mid; ++i) {
        const uint8_t* r = data + 24 + i * 28;
        off += be32(r + 4) * be32(r + 8);
    }
    return off;
}

void testFontOffsets() {
    static const char* kFaces[] = {"sans_title22", "sans_row17", "sans_body13",
                                   "sans_meta12",  "sans_hint11", "mono_kv12"};
    for (const char* face : kFaces) {
        char path[256];
        snprintf(path, sizeof(path), "../../main/fonts/%s.bin", face);
        FILE* f = fopen(path, "rb");
        CHECK(f != nullptr);
        if (f == nullptr) continue;
        fseek(f, 0, SEEK_END);
        const long size = ftell(f);
        fseek(f, 0, SEEK_SET);
        std::vector<uint8_t> blob((size_t)size);
        CHECK_EQ(fread(blob.data(), 1, blob.size(), f), blob.size());
        fclose(f);
        if (blob.size() < 24) continue;
        const uint32_t count = be32(blob.data());
        std::vector<uint32_t> offsets(count + 1);
        uint32_t built = 0;
        CHECK(om::ui::fontBuildOffsets(blob.data(), (uint32_t)blob.size(), offsets.data(), count + 1, &built));
        CHECK_EQ(built, count);
        for (uint32_t i = 0; i < count; ++i) CHECK_EQ(offsets[i], oldBitmapOffset(blob.data(), i));
        CHECK_EQ(offsets[count], oldBitmapOffset(blob.data(), count));
    }
}

// ------------------------------------------------------------------------------------ P2 wrap / cache

// v129's seqLen/isSpace/wrapText body, kept as the reference.
int oldSeqLen(const char* p, const char* end) {
    const unsigned char c = (unsigned char)*p;
    int n = 1;
    if (c >= 0xF0) n = 4;
    else if (c >= 0xE0) n = 3;
    else if (c >= 0xC0) n = 2;
    if (p + n > end) return 1;
    for (int i = 1; i < n; ++i)
        if (((unsigned char)p[i] & 0xC0) != 0x80) return 1;
    return n;
}
bool oldIsSpace(char c) { return c == ' ' || c == '\t'; }

long g_visits = 0;

int fakeMeasure(void*, const char* p, int len) {
    g_visits += len;
    int n = 0;
    for (int i = 0; i < len;) {
        om::ui::TextUnit u;
        const int next = om::ui::textUnitAt(p, len, i, &u);
        if (next <= i) break;
        i = next;
        if (!u.zero) ++n;
    }
    return n * 10;
}

// A unit-aware fake font: emoji 26 px, everything else 10; a selector/tone/ZWJ adds nothing.
int unitMeasure(void*, const char* p, int len) {
    g_visits += len;
    int w = 0;
    for (int i = 0; i < len;) {
        om::ui::TextUnit u;
        const int next = om::ui::textUnitAt(p, len, i, &u);
        if (next <= i) break;
        i = next;
        if (u.zero) continue;
        w += (u.cp >= 0x1F000u) ? 26 : 10;
    }
    return w;
}

om::mc::Wrapped oldWrap(const char* text, int width, om::mc::MeasureFn measure, void* ctx) {
    om::mc::Wrapped out;
    if (text == nullptr || text[0] == '\0') {
        out.count = 1;
        return out;
    }
    const char* const begin = text;
    const char* const end = text + strlen(text);
    if (width <= 0 || measure == nullptr) {
        out.line[0].start = 0;
        out.line[0].len = (uint16_t)(end - begin);
        out.count = 1;
        return out;
    }
    const char* p = begin;
    while (p < end && out.count < om::mc::kMaxLines) {
        while (p < end && oldIsSpace(*p)) ++p;
        if (p >= end) break;
        const char* lineStart = p;
        const char* fitsEnd = p;
        const char* lastSpace = nullptr;
        const char* q = p;
        while (q < end) {
            const int n = oldSeqLen(q, end);
            if (measure(ctx, lineStart, (int)(q + n - lineStart)) > width) break;
            q += n;
            fitsEnd = q;
            if (q < end && oldIsSpace(*q)) lastSpace = q;
        }
        bool clippedHere = false;
        if (fitsEnd == lineStart) {
            fitsEnd = lineStart + oldSeqLen(lineStart, end);
            clippedHere = true;
        }
        const char* lineEnd = fitsEnd;
        if (fitsEnd < end && lastSpace != nullptr && lastSpace > lineStart) lineEnd = lastSpace;
        out.line[out.count].start = (uint16_t)(lineStart - begin);
        out.line[out.count].len = (uint16_t)(lineEnd - lineStart);
        ++out.count;
        p = lineEnd;
        if (lineEnd == fitsEnd && clippedHere) {
            out.clipped = true;
            break;
        }
    }
    if (p < end) {
        const char* rest = p;
        while (rest < end && oldIsSpace(*rest)) ++rest;
        if (rest < end) out.clipped = true;
    }
    if (out.count == 0) {
        out.line[0].start = 0;
        out.line[0].len = 0;
        out.count = 1;
    }
    return out;
}

bool sameWrapped(const om::mc::Wrapped& a, const om::mc::Wrapped& b) {
    if (a.count != b.count || a.clipped != b.clipped) return false;
    for (int i = 0; i < a.count; ++i)
        if (a.line[i].start != b.line[i].start || a.line[i].len != b.line[i].len) return false;
    return true;
}

void testWrapMatchesOld() {
    const char* corpus[] = {
        "",
        "hello",
        "aaa bbb ccc ddd eee",
        "https://example.com/a/very/long/url/that/must/hard/break/and/keep/going/for/a/while",
        "Zdravo \xC4\x8D\xC5\xA1\xC5\xBE \xC4\x91",
        "@[Ana Novak] to je odgovor zelo dolg in se mora prelomiti",
        "\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBD test \xF0\x9F\x87\xB8\xF0\x9F\x87\xAE",
        "family \xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7 ok",
        "exactly ten!",
        "01234567890123456789012345678901234567890123456789",
    };
    const int widths[] = {1, 10, 50, 60, 100, 137, 300};
    for (const char* s : corpus) {
        for (int w : widths) {
            const om::mc::Wrapped oldw = oldWrap(s, w, fakeMeasure, nullptr);
            const om::mc::Wrapped neww = om::mc::wrapText(s, w, fakeMeasure, nullptr);
            CHECK(sameWrapped(oldw, neww));
        }
    }
    // 160-byte text (the MeshCore cap) at the real body width.
    std::string big;
    while (big.size() < 160) big += "word ";
    big.resize(160);
    CHECK(sameWrapped(oldWrap(big.c_str(), 545, fakeMeasure, nullptr),
                      om::mc::wrapText(big.c_str(), 545, fakeMeasure, nullptr)));

    // Emoji-aware measure too (the production Font path).
    const char* emoji = "hi \xF0\x9F\x91\x8D\xF0\x9F\x8F\xBD and \xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9 end";
    for (int w : widths) {
        CHECK(sameWrapped(oldWrap(emoji, w, unitMeasure, nullptr), om::mc::wrapText(emoji, w, unitMeasure, nullptr)));
    }
}

void testWrapIsLinear() {
    std::string big;
    while (big.size() < 160) big += "abcdefgh ";
    big.resize(160);
    g_visits = 0;
    (void)om::mc::wrapText(big.c_str(), 545, fakeMeasure, nullptr);
    CHECK(g_visits <= 8 * (long)big.size());   // v129 was O(L^2): ~L^2/2 visits
}

void testWrapCache() {
    om::mc::WrapCache cache;
    char texts[64][96];
    for (int i = 0; i < 64; ++i) {
        snprintf(texts[i], sizeof(texts[i]), "message number %d with some words", i);
        const om::mc::Wrapped w = om::mc::wrapText(texts[i], 100, fakeMeasure, nullptr);
        cache.put((uint32_t)(i + 1), 3, 100, texts[i], w);
    }
    for (int i = 0; i < 64; ++i) {
        const om::mc::Wrapped* got = cache.find((uint32_t)(i + 1), 3, 100, texts[i]);
        CHECK(got != nullptr);
        if (got != nullptr) {
            const om::mc::Wrapped w = om::mc::wrapText(texts[i], 100, fakeMeasure, nullptr);
            CHECK(sameWrapped(*got, w));
        }
    }
    // A changed drawn text is a miss, even under the same seq.
    CHECK(cache.find(1, 3, 100, "different") == nullptr);
    // A changed width or face is a miss too.
    CHECK(cache.find(1, 3, 99, texts[0]) == nullptr);
    CHECK(cache.find(1, 4, 100, texts[0]) == nullptr);
    cache.clear();
    CHECK(cache.find(1, 3, 100, texts[0]) == nullptr);
}

// ------------------------------------------------------------------------------------ P3 one-pass clip

const char* oldClip(char* buf, size_t n, const std::vector<uint32_t>& cp, const char* utf8, int max_w,
                    int (*width)(const char*, int), int ell_w) {
    buf[0] = '\0';
    if (utf8 == nullptr || max_w <= 0) return buf;
    if (width(utf8, (int)strlen(utf8)) <= max_w) {
        snprintf(buf, n, "%s", utf8);
        return buf;
    }
    size_t keep = 0, i = 0;
    while (utf8[i] != '\0') {
        const unsigned char c = (unsigned char)utf8[i];
        size_t step = 1;
        if ((c & 0xE0) == 0xC0) step = 2;
        else if ((c & 0xF0) == 0xE0) step = 3;
        else if ((c & 0xF8) == 0xF0) step = 4;
        if (keep + step + 3 >= n) break;
        memcpy(&buf[keep], &utf8[i], step);
        buf[keep + step] = '\0';
        if (width(buf, (int)strlen(buf)) + ell_w > max_w) break;
        keep += step;
        i += step;
    }
    memcpy(&buf[keep], "\xE2\x80\xA6", 3);
    buf[keep + 3] = '\0';
    (void)cp;
    return buf;
}

int clipFakeC(const char* p, int len) {
    g_visits += len;
    int n = 0;
    for (int i = 0; i < len; ++i)
        if (((unsigned char)p[i] & 0xC0) != 0x80) ++n;
    return n * 10;
}
int clipFake(void* ctx, const char* p, int len) {
    (void)ctx;
    return clipFakeC(p, len);
}
void* const kClipCtx = nullptr;

void testClipMatchesOld() {
    const char* corpus[] = {
        "", "short", "exactly ten!", "0123456789012345", "\xC4\x8D\xC5\xA1\xC5\xBE abcdefghijklmnop",
        "\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBD emoji and words", "a b c d e f g h i j k l m n o p",
    };
    const int widths[] = {0, 1, 10, 30, 50, 80, 100, 200};
    for (const char* s : corpus) {
        for (int w : widths) {
            char oldb[256], newb[256];
            oldClip(oldb, sizeof(oldb), {}, s, w, clipFakeC, 10);
            const int ell_w = 10;
            const int keep = om::ui::textClipFit(s, w, ell_w, (int)sizeof(newb), clipFake, kClipCtx);
            if (w <= 0) {
                snprintf(newb, sizeof(newb), "%s", "");
            } else if (clipFakeC(s, (int)strlen(s)) <= w) {
                snprintf(newb, sizeof(newb), "%s", s);
            } else {
                memcpy(newb, s, (size_t)keep);
                memcpy(newb + keep, "\xE2\x80\xA6", 3);
                newb[keep + 3] = '\0';
            }
            CHECK(strcmp(oldb, newb) == 0);
        }
    }
    // A string that just fits must come back untouched (no ellipsis).
    char buf[32];
    const int keep = om::ui::textClipFit("exactly ten!", 130, 10, (int)sizeof(buf), clipFake, kClipCtx);
    CHECK_EQ(keep, (int)strlen("exactly ten!"));
}

void testClipIsLinear() {
    std::string s;
    while (s.size() < 200) s += "abcdefgh";
    g_visits = 0;
    (void)om::ui::textClipFit(s.c_str(), 300, 10, 256, clipFake, kClipCtx);
    CHECK(g_visits <= 2 * (long)s.size());
}

// ------------------------------------------------------------------------------------ P4 focus by key

void setPrefix(om::rptr::Found& f, uint8_t b) {
    f = om::rptr::Found();
    for (int i = 0; i < 6; ++i) f.prefix[i] = (uint8_t)(b + i);
}

void testRptrFocusByKey() {
    om::rptr::FoundList shared;
    shared.count = 3;
    setPrefix(shared.rows[0], 0x10);   // A
    setPrefix(shared.rows[1], 0x20);   // B  <- focused
    setPrefix(shared.rows[2], 0x30);   // C

    // The draw sorted a copy differently: C, A, B. Its index 1 is A, not the focused B.
    om::rptr::FoundList drawn;
    drawn.count = 3;
    drawn.rows[0] = shared.rows[2];
    drawn.rows[1] = shared.rows[0];
    drawn.rows[2] = shared.rows[1];
    const int drawn_index = 1;
    CHECK_EQ(drawn.rows[drawn_index].prefix[0], 0x10);   // the OLD index resolved to A in the shared list

    uint8_t key[6];
    memcpy(key, shared.rows[1].prefix, sizeof(key));
    const int at = om::rptr::rptrFocusRow(shared, true, key);
    CHECK_EQ(at, 1);
    CHECK_EQ(shared.rows[at].prefix[0], 0x20);   // the NEW rule resolves B, the focused row

    // A key that left the list: -1 (the handler does nothing and redraws).
    uint8_t gone[6] = {0x77, 0x77, 0x77, 0x77, 0x77, 0x77};
    CHECK_EQ(om::rptr::rptrFocusRow(shared, true, gone), -1);
    CHECK_EQ(om::rptr::rptrFocusRow(shared, false, key), -1);
}

// ------------------------------------------------------------------------------------ P6 frozen order

bool oldFrozenSync(om::ui::NodesFrozen& f, const om::mc::ContactStore& s) {
    bool changed = false;
    int n = 0;
    for (int i = 0; i < f.count; ++i) {
        const int ci = f.order[i];
        if (ci < 0 || ci >= (int)s.count) {
            changed = true;
            continue;
        }
        if (n != i) f.order[n] = ci;
        n++;
    }
    for (int ci = 0; ci < (int)s.count && n < (int)om::mc::kMaxContacts; ++ci) {
        bool have = false;
        for (int i = 0; i < n; ++i)
            if (f.order[i] == ci) {
                have = true;
                break;
            }
        if (!have) {
            f.order[n++] = ci;
            changed = true;
        }
    }
    f.count = n;
    return changed;
}

bool sameFrozen(const om::ui::NodesFrozen& a, const om::ui::NodesFrozen& b) {
    if (a.count != b.count) return false;
    for (int i = 0; i < a.count; ++i)
        if (a.order[i] != b.order[i]) return false;
    return true;
}

void testFrozenSyncMatch() {
    uint32_t seed = 0x12345678;
    auto rnd = [&]() { return (seed = seed * 1664525u + 1013904223u); };
    om::mc::ContactStore s;
    for (int round = 0; round < 50; ++round) {
        s.count = rnd() % 400;
        for (size_t i = 0; i < s.count; ++i) {
            s.c[i] = om::mc::Contact();
            s.c[i].pub[0] = (uint8_t)i;
        }
        om::ui::NodesFrozen a, b;
        const int start = (int)(rnd() % 200);
        for (int i = 0; i < start; ++i) a.order[a.count++] = (int)(rnd() % 500) - 50;   // some gone/out of range
        b = a;
        const bool ca = om::ui::nodesFrozenSync(a, s);
        const bool cb = oldFrozenSync(b, s);
        CHECK_EQ(ca, cb);
        CHECK(sameFrozen(a, b));
    }
    // A realistic 2,000-row table: the new append pass stays the same order in the same one call.
    s.count = om::mc::kMaxContacts;
    for (size_t i = 0; i < s.count; ++i) s.c[i].pub[0] = (uint8_t)i;
    om::ui::NodesFrozen f;
    for (int i = 0; i < 1000; ++i) f.order[f.count++] = i * 2;
    om::ui::NodesFrozen g = f;
    CHECK_EQ(om::ui::nodesFrozenSync(f, s), oldFrozenSync(g, s));
    CHECK(sameFrozen(f, g));
    CHECK_EQ(f.count, (int)om::mc::kMaxContacts);
}

// ------------------------------------------------------------------------------------ P8 seen floor

void testSeenWriteDue() {
    CHECK(!om::sdhistory::seenWriteDue(false, 1000, 0, false));
    CHECK(om::sdhistory::seenWriteDue(true, 1000, 0, false));       // first point writes at once
    CHECK(om::sdhistory::seenWriteDue(true, 1000, 500, true));      // leave/goodbye forces
    CHECK(!om::sdhistory::seenWriteDue(true, 29999, 1000, false));  // < 30 s
    CHECK(om::sdhistory::seenWriteDue(true, 31000, 1000, false));   // >= 30 s
    // 32-bit wrap: still one 30 s interval (0xFFFFFFFF -> 30000 is 30001 ms later).
    CHECK(om::sdhistory::seenWriteDue(true, 30000, 0xFFFFFFFFu, false));
    CHECK(!om::sdhistory::seenWriteDue(true, 5, 0xFFFFFFF0u, false));   // only 21 ms after the wrap point
}

// ------------------------------------------------------------------------------------ P5 unread/summaries

void oldUnreadTotals(const om::mc::MessageRing& r, const om::mc::ReadState& rs, size_t channels,
                     const om::mc::DmRing& d, const om::mc::ContactStore& s, uint32_t* ch, uint32_t* dm) {
    uint32_t c = 0;
    for (size_t i = 0; i < channels && i < om::mc::kMaxChannels; ++i)
        c += om::mc::unreadForChannel(r, rs, (uint8_t)i);
    uint32_t u = 0;
    for (size_t i = 0; i < s.count && i < om::mc::kMaxContacts; ++i) {
        if (om::mc::contactKeyIncomplete(s.c[i].pub)) continue;
        u += om::mc::dmUnreadForPeer(d, s, s.c[i].pub);
    }
    *ch = c;
    *dm = u;
}

size_t oldDmSummaries(const om::mc::DmRing& r, const om::mc::ContactStore& s, om::mc::DmSummary* out,
                      size_t max_out) {
    size_t n = 0;
    for (size_t i = r.count; i > 0 && n < max_out; i--) {
        const om::mc::DmMessage* m = om::mc::dmAt(r, i - 1);
        bool later = false;
        for (size_t j = i; j < r.count; j++) {
            if (memcmp(om::mc::dmAt(r, j)->peer_pub, m->peer_pub, 32) == 0) {
                later = true;
                break;
            }
        }
        if (later) continue;
        out[n++] = om::mc::dmSummaryForPeer(r, s, m->peer_pub);
    }
    return n;
}

void fillStore(om::mc::ContactStore& s, int n) {
    for (int i = 0; i < n; ++i) {
        uint8_t pub[32] = {0};
        pub[0] = (uint8_t)(i + 1);
        pub[1] = 0xA5;
        char name[16];
        snprintf(name, sizeof(name), "N%d", i);
        om::mc::contactsUpsert(s, pub, name, 1, 1, 100 + i, 1000 + i, -70, 52);
        s.c[i].dm_seen = (uint32_t)(i % 7);
    }
    s.serial++;
}

void addDm(om::mc::DmRing& d, int peer, uint32_t seq_hint, bool outgoing) {
    om::mc::DmMessage m;
    m.peer_pub[0] = (uint8_t)(peer + 1);
    m.peer_pub[1] = 0xA5;
    m.outgoing    = outgoing;
    m.ts          = 1000 + seq_hint;
    m.local_ts    = 1000 + seq_hint;
    m.log_id      = seq_hint + 1;
    snprintf(m.text, sizeof(m.text), "dm %u", (unsigned)seq_hint);
    snprintf(m.peer_name, sizeof(m.peer_name), "P%d", peer);
    om::mc::dmPush(d, m);
}

void testUnreadMatchAndCache() {
    uint32_t seed = 0xC0FFEE;
    auto rnd = [&]() { return (seed = seed * 1103515245u + 12345u); };
    for (int round = 0; round < 20; ++round) {
        om::mc::ContactStore s;
        om::mc::DmRing       d;
        om::mc::MessageRing  r;
        om::mc::ReadState    rs;
        const int contacts = 1 + (int)(rnd() % 24);
        fillStore(s, contacts);
        const int dms = (int)(rnd() % 120);
        for (int i = 0; i < dms; ++i)
            addDm(d, (int)(rnd() % (contacts + 3)), (uint32_t)i, (rnd() & 1) != 0);
        const int msgs = (int)(rnd() % 120);
        for (int i = 0; i < msgs; ++i) {
            om::mc::Message m;
            m.channel = (uint8_t)(rnd() % 8);
            m.outgoing = (rnd() & 1) != 0;
            snprintf(m.text, sizeof(m.text), "msg %d", i);
            om::mc::messagesPush(r, m);
        }
        if (msgs > 0) om::mc::markChannelRead(r, rs, 0);
        if (contacts > 2 && !d.m) continue;

        uint32_t new_ch = 0, new_dm = 0, old_ch = 0, old_dm = 0;
        om::mc::unreadTotals(r, rs, 8, d, s, &new_ch, &new_dm);
        oldUnreadTotals(r, rs, 8, d, s, &old_ch, &old_dm);
        CHECK_EQ(new_ch, old_ch);
        CHECK_EQ(new_dm, old_dm);

        om::mc::DmSummary a[8], b[8];
        const size_t na = om::mc::dmThreadSummaries(d, s, a, 8);
        const size_t nb = oldDmSummaries(d, s, b, 8);
        CHECK_EQ(na, nb);
        for (size_t i = 0; i < std::min(na, nb); ++i) {
            CHECK_EQ(a[i].has, b[i].has);
            CHECK_EQ(a[i].contact, b[i].contact);
            CHECK_EQ(a[i].unread, b[i].unread);
            CHECK_EQ(a[i].ts, b[i].ts);
            CHECK(strcmp(a[i].name ? a[i].name : "", b[i].name ? b[i].name : "") == 0);
            CHECK(strcmp(a[i].text ? a[i].text : "", b[i].text ? b[i].text : "") == 0);
        }

        // The cache is a pure keyed memo: unchanged inputs recompute 0 times, each real move once.
        om::mc::UnreadCache cache;
        uint32_t c1 = 0, c2 = 0;
        om::mc::unreadTotalsCached(r, rs, 8, d, s, cache, &c1, &c2);
        CHECK_EQ(cache.recomputes, 1);
        CHECK_EQ(c1, new_ch);
        CHECK_EQ(c2, new_dm);
        om::mc::unreadTotalsCached(r, rs, 8, d, s, cache, &c1, &c2);
        CHECK_EQ(cache.recomputes, 1);   // no movement: no recount
        addDm(d, 0, 999, false);
        om::mc::unreadTotalsCached(r, rs, 8, d, s, cache, &c1, &c2);
        CHECK_EQ(cache.recomputes, 2);
        om::mc::dmMarkPeerRead(d, s, s.c[0].pub);
        om::mc::unreadTotalsCached(r, rs, 8, d, s, cache, &c1, &c2);
        CHECK_EQ(cache.recomputes, 3);
    }
}

}  // namespace

int main() {
    testFontOffsets();
    testWrapMatchesOld();
    testWrapIsLinear();
    testWrapCache();
    testClipMatchesOld();
    testClipIsLinear();
    testRptrFocusByKey();
    testFrozenSyncMatch();
    testSeenWriteDue();
    testUnreadMatchAndCache();
    printf("test_scan_p: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
