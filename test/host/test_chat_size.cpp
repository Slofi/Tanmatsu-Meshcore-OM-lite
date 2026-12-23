// SPDX-License-Identifier: MIT
// S555 (Filip): the open chat's message text size (core/chat_size.h).
//
// What is pinned here is exactly what the Settings row, the wrap/scroll and the page draw run:
//   · the ONE size table (Small = today, Medium, Large) and its real embedded-face metrics: a face fits its
//     line box, the incoming "23:59" stamp clears body X0 = 76 at every size, the composer box never overlaps
//     the message area (the 2 px drift is gone), and chatWindow()/chatSelScrollKeep() still agree at every size;
//   · the NVS default (absent = Small) and the Small -> Medium -> Large -> Small cycle;
//   · a real size change resets scroll/selection and invalidates the wrap cache, while the same size does not;
//   · an ARMED test: the wrap entry point (chatWrapStyle, main.cpp) and the draw entry point (chatDrawStyle,
//     chat_page.cpp) return the SAME body face and line height for every size. Arming one side alone fails it.
#include <stdio.h>
#include <string.h>

#include "../../main/tm_theme.h"   // pure constants: kTmW/H, kTmPad, kTmStatusH, kTmHeadH, kTmHintH
#include "chat_layout.h"
#include "chat_select.h"
#include "chat_size.h"
#include "chat_wrap_cache.h"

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
      printf("FAIL %s:%d  %s == %s (got %ld, want %ld)\n", __FILE__, __LINE__,      \
             #got, #want, g_, w_);                                                   \
      ++g_failures;                                                                  \
      return;                                                                        \
    }                                                                                \
  } while (0)

#define CHECK_STR(got, want)                                                        \
  do {                                                                              \
    ++g_checks;                                                                     \
    const char* g_ = (got);                                                         \
    const char* w_ = (want);                                                        \
    if (g_ == nullptr || strcmp(g_, w_) != 0) {                                     \
      printf("FAIL %s:%d  %s == \"%s\" (got \"%s\")\n", __FILE__, __LINE__, #got,   \
             w_, g_ != nullptr ? g_ : "(null)");                                    \
      ++g_failures;                                                                 \
      return;                                                                       \
    }                                                                               \
  } while (0)

// ------------------------------------------------------------------------------------------ real VLW faces
// The same 24-byte header + 28-byte glyph records main/font.cpp reads. The test uses the REAL embedded faces,
// so "the face fits the line box" and "the stamp clears body X0" are measured, not guessed.
struct VFont {
    int ascent  = 0;
    int descent = 0;
    int adv[256] = {0};
    bool ok = false;
};

int be32u(const unsigned char* p) {
    return ((int)p[0] << 24) | ((int)p[1] << 16) | ((int)p[2] << 8) | (int)p[3];
}

bool loadVFont(const char* path, VFont* out) {
    FILE* f = fopen(path, "rb");
    if (f == nullptr) return false;
    unsigned char hdr[24];
    if (fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr)) {
        fclose(f);
        return false;
    }
    const int count = be32u(hdr + 0);
    out->ascent     = be32u(hdr + 16);
    out->descent    = be32u(hdr + 20);
    for (int i = 0; i < count; ++i) {
        unsigned char rec[28];
        if (fread(rec, 1, sizeof(rec), f) != sizeof(rec)) break;
        const int code = be32u(rec + 0);
        const int adv  = be32u(rec + 12);
        if (code >= 0 && code < 256) out->adv[code] = adv;
    }
    fclose(f);
    out->ok = true;
    return true;
}

VFont g_title, g_row, g_body, g_meta, g_hint, g_kv;

bool loadFaces() {
    const bool a = loadVFont("../../main/fonts/sans_title22.bin", &g_title);
    const bool b = loadVFont("../../main/fonts/sans_row17.bin", &g_row);
    const bool c = loadVFont("../../main/fonts/sans_body13.bin", &g_body);
    const bool d = loadVFont("../../main/fonts/sans_meta12.bin", &g_meta);
    const bool e = loadVFont("../../main/fonts/sans_hint11.bin", &g_hint);
    const bool f = loadVFont("../../main/fonts/mono_kv12.bin", &g_kv);
    return a && b && c && d && e && f;
}

const VFont* fontForMsgFace(om::mc::MsgFace face) {
    switch (face) {
        case om::mc::MsgFace::Title: return &g_title;
        case om::mc::MsgFace::Row:   return &g_row;
        case om::mc::MsgFace::Body:  return &g_body;
        case om::mc::MsgFace::Meta:  return &g_meta;
        case om::mc::MsgFace::Hint:  return &g_hint;
        case om::mc::MsgFace::Kv:    return &g_kv;
    }
    return nullptr;
}

int faceLineH(om::mc::MsgFace face) {
    const VFont* f = fontForMsgFace(face);
    return (f != nullptr) ? f->ascent + f->descent : 0;
}

int faceWidth(om::mc::MsgFace face, const char* s) {
    const VFont* f = fontForMsgFace(face);
    if (f == nullptr || s == nullptr) return 0;
    int w = 0;
    for (const unsigned char* p = (const unsigned char*)s; *p != 0; ++p) w += f->adv[*p];
    return w;
}

// The real measure the wrap uses, over the body face's advances (ASCII test text; enough for the line count).
int fontMeasure(void* ctx, const char* ptr, int len) {
    const VFont* f = (const VFont*)ctx;
    if (f == nullptr || ptr == nullptr) return 0;
    int w = 0;
    for (int i = 0; i < len; ++i) {
        const unsigned char c = (unsigned char)ptr[i];
        if ((c & 0xC0) == 0x80) continue;   // continuation byte: one unit already counted
        w += f->adv[c];
    }
    return w;
}

// The open chat's geometry, built with the same panel chrome the page hands core/chat_size.h.
om::mc::ChatGeometry geomFor(om::mc::MsgSize s) {
    const int work_bot = om::ui::kTmH - om::ui::kTmHintH;
    const int area_top = om::ui::kTmStatusH + om::ui::kTmHeadH + om::mc::kChatTitleBandH;
    return om::mc::chatGeometry(s, work_bot, area_top);
}

// Simulate chat_page.cpp's draw loop for the window it is handed: every message must pass chatMessageFits(),
// and the final pixel must stay above the composer. Returns the y after the last message (bottom), or -1 if
// a message did not fit.
int simulateDraw(const om::mc::ChatGeometry& g, const int* line_counts, int first, int last) {
    int y = g.first_y;
    for (int i = first; i <= last; ++i) {
        const int body_lines = line_counts[i] > 0 ? line_counts[i] - 1 : 1;
        if (!om::mc::chatMessageFits(g, y, body_lines)) return -1;
        y += g.style.head_h + body_lines * g.style.line_h + g.style.gap_h;
    }
    return y - g.style.gap_h;
}

// ------------------------------------------------------------------------------------------ 1. the table
void testTableAndFaces() {
    printf("test  the ONE message size table: Small = today, Medium, Large; faces fit their boxes\n");
    CHECK_EQ(om::mc::kMsgSizeCount, 3);

    const om::mc::MsgSizeSpec& small = om::mc::msgSizeSpec(om::mc::MsgSize::Small);
    CHECK(small.body_face == om::mc::MsgFace::Body);
    CHECK(small.sender_face == om::mc::MsgFace::Meta);
    CHECK(small.time_face == om::mc::MsgFace::Hint);
    CHECK(small.composer_face == om::mc::MsgFace::Body);
    CHECK_EQ(small.line_h, 22);
    CHECK_EQ(small.head_h, 22);
    CHECK_EQ(small.gap_h, 8);
    CHECK_EQ(small.composer_h, 52);

    const om::mc::MsgSizeSpec& med = om::mc::msgSizeSpec(om::mc::MsgSize::Medium);
    CHECK(med.body_face == om::mc::MsgFace::Row);
    CHECK(med.sender_face == om::mc::MsgFace::Body);
    CHECK(med.time_face == om::mc::MsgFace::Meta);
    CHECK(med.composer_face == om::mc::MsgFace::Row);
    CHECK_EQ(med.line_h, 26);
    CHECK_EQ(med.head_h, 26);
    CHECK_EQ(med.gap_h, 8);
    CHECK_EQ(med.composer_h, 56);

    const om::mc::MsgSizeSpec& large = om::mc::msgSizeSpec(om::mc::MsgSize::Large);
    CHECK(large.body_face == om::mc::MsgFace::Title);
    CHECK(large.sender_face == om::mc::MsgFace::Row);
    CHECK(large.time_face == om::mc::MsgFace::Body);
    CHECK(large.composer_face == om::mc::MsgFace::Title);
    CHECK_EQ(large.line_h, 32);
    CHECK_EQ(large.head_h, 32);
    CHECK_EQ(large.gap_h, 8);
    CHECK_EQ(large.composer_h, 62);

    for (int i = 0; i < om::mc::kMsgSizeCount; ++i) {
        const om::mc::MsgSizeSpec& sp = om::mc::msgSizeSpec((om::mc::MsgSize)i);
        CHECK_EQ(sp.head_h, sp.line_h);   // chatWindow budgets head + body as uniform lines
        // Every face must fit the box the table gives it (with the shared caret cap for the composer).
        CHECK(faceLineH(sp.body_face) <= sp.line_h);
        CHECK(faceLineH(sp.sender_face) <= sp.head_h);
        CHECK(faceLineH(sp.time_face) <= sp.head_h);
        CHECK(faceLineH(sp.composer_face) <= sp.composer_h - 4);
        CHECK(om::mc::chatCaretHeight(sp.composer_h, faceLineH(sp.composer_face)) ==
              faceLineH(sp.composer_face));
    }
    // Sizes really grow: the line boxes are 22 / 26 / 32 as approved, and composer boxes 52 / 56 / 62.
    CHECK(small.line_h < med.line_h && med.line_h < large.line_h);
    CHECK(small.composer_h < med.composer_h && med.composer_h < large.composer_h);
    // The three body faces are distinct, so a wrap cache keyed by the face can never mix sizes.
    CHECK(small.body_face != med.body_face && med.body_face != large.body_face &&
          small.body_face != large.body_face);
}

// ------------------------------------------------------------------------------------------ 2. the stamp
void testIncomingStampClearsBodyX0() {
    printf("test  the incoming stamp clears body X0 = 76 at every size (measured on the real fonts)\n");
    const int pad     = om::ui::kTmPad;
    const int stamp_x = pad + 4;
    const int body_x0 = pad + om::mc::kChatBodyLeftInset;
    CHECK_EQ(body_x0, 76);   // the page's incoming text edge

    for (int i = 0; i < om::mc::kMsgSizeCount; ++i) {
        const om::mc::MsgSize      s  = (om::mc::MsgSize)i;
        const om::mc::MsgSizeSpec& sp = om::mc::msgSizeSpec(s);
        // The stamp is drawn at (kTmPad + 4) in the time face. "23:59" is the widest HH:MM form.
        const int w24 = faceWidth(sp.time_face, "23:59");
        const int w09 = faceWidth(sp.time_face, "09:12");
        CHECK(w24 > 0 && w09 > 0);
        CHECK(stamp_x + w24 <= body_x0);
        CHECK(stamp_x + w09 <= body_x0);
        printf("  %-6s time face width 23:59 = %d px -> ends at %d, body X0 = %d\n", om::mc::msgSizeLabel(s),
               w24, stamp_x + w24, body_x0);
    }
}

// ------------------------------------------------------------------------------------------ 3. no overlap
void testComposerAndMessageAreaNeverOverlap() {
    printf("test  composer box and message area never overlap; the old 2 px drift is rejected\n");
    for (int i = 0; i < om::mc::kMsgSizeCount; ++i) {
        const om::mc::MsgSize      s = (om::mc::MsgSize)i;
        const om::mc::MsgSizeSpec& sp = om::mc::msgSizeSpec(s);
        const om::mc::ChatGeometry g  = geomFor(s);
        const int work_bot = om::ui::kTmH - om::ui::kTmHintH;

        CHECK_EQ(g.composer_top, work_bot - sp.composer_h - om::mc::kChatComposerLift);
        CHECK_EQ(g.composer_bottom, g.composer_top + sp.composer_h);
        CHECK_EQ(g.composer_bottom, work_bot - om::mc::kChatComposerLift);
        CHECK(g.composer_bottom < work_bot);   // never reaches the hint bar
        CHECK_EQ(g.area_bottom, g.composer_top - om::mc::kChatAreaClearance);
        CHECK(g.area_bottom < g.composer_top);   // the whole budgeted message area is above the composer
        CHECK(g.area_height > 0);
        CHECK(g.first_y < g.composer_top);
        // A 4-line message (kMaxLines, never raised) starts at first_y and still fits above the composer.
        CHECK(om::mc::chatMessageFits(g, g.first_y, om::mc::kMaxLines));

        // Exact boundary: ending ON composer_top fits, ending ONE px into the composer does not.
        const int h1   = om::mc::chatMessageHeight(g, 1);
        const int y_ok = g.composer_top - h1;
        CHECK(om::mc::chatMessageFits(g, y_ok, 1));
        CHECK(!om::mc::chatMessageFits(g, y_ok + 1, 1));
        // ARMED against the old draw guard (`> kTmChatBot + gap` = composer_top + 2): that exact message
        // ended 2 px inside the composer box and MUST be refused now.
        CHECK(!om::mc::chatMessageFits(g, g.composer_top + 2 - h1, 1));

        // The composer fits its face and caret inside the box.
        const int caret = om::mc::chatCaretHeight(sp.composer_h, faceLineH(sp.composer_face));
        CHECK(caret >= 4 && caret <= sp.composer_h - 4);
    }
}

// ------------------------------------------------------------------------------------------ 4. window consistency
void testWindowAndSelectionConsistency() {
    printf("test  chatWindow / chatSelScrollKeep stay consistent and above the composer at every size\n");
    // 12 messages; each value is 1 head line + N-1 body lines (the main.cpp model). Some hit kMaxLines = 4.
    const int lc[] = {2, 5, 3, 1, 4, 2, 1, 3, 5, 2, 1, 4};
    const int n    = (int)(sizeof(lc) / sizeof(lc[0]));

    for (int si = 0; si < om::mc::kMsgSizeCount; ++si) {
        const om::mc::MsgSize      s  = (om::mc::MsgSize)si;
        const om::mc::MsgSizeSpec& sp = om::mc::msgSizeSpec(s);
        const om::mc::ChatGeometry g  = geomFor(s);

        // Another pin of head_h == line_h: chatWindow's `n*line_h` is the drawn head + body height.
        for (int i = 0; i < n; ++i) {
            const int body_lines = lc[i] - 1;
            CHECK_EQ(sp.head_h + body_lines * sp.line_h, lc[i] * sp.line_h);
            CHECK(om::mc::chatMessageFits(g, g.first_y, body_lines));   // even a 4-line message fits at first_y
        }

        // Pinned to the newest message (scroll 0): the newest is on screen, and the whole drawn window is
        // above the composer.
        const om::mc::Window w0 = om::mc::chatWindow(lc, n, sp.line_h, sp.gap_h, g.area_height, 0);
        CHECK_EQ(w0.last, n - 1);
        CHECK(w0.first >= 0 && w0.first <= w0.last);
        CHECK(w0.max_scroll >= 0);
        const int bottom0 = simulateDraw(g, lc, w0.first, w0.last);
        CHECK(bottom0 >= 0);
        CHECK(bottom0 <= g.composer_top);

        // Scrolling back as far as chatWindow allows still draws cleanly above the composer.
        const om::mc::Window wmax =
            om::mc::chatWindow(lc, n, sp.line_h, sp.gap_h, g.area_height, 9999);
        CHECK(wmax.first >= 0 && wmax.first <= wmax.last && wmax.last <= n - 1);
        const int bottomMax = simulateDraw(g, lc, wmax.first, wmax.last);
        CHECK(bottomMax >= 0);
        CHECK(bottomMax <= g.composer_top);

        // Selection: keep the box visible for every message from several previous scrolls, and make sure
        // the selected message is in the unclamped chatWindowAt window, drawn above the composer.
        for (int idx = 0; idx < n; ++idx) {
            const int prevs[] = {0, 1, 3, n - 1};
            for (int pi = 0; pi < 4; ++pi) {
                const int scroll =
                    om::ui::chatSelScrollKeep(lc, n, sp.line_h, sp.gap_h, g.area_height, prevs[pi], idx);
                CHECK(scroll >= 0 && scroll <= n - 1);
                const om::mc::Window wa =
                    om::mc::chatWindowAt(lc, n, sp.line_h, sp.gap_h, g.area_height, scroll);
                CHECK(wa.first >= 0 && wa.last >= wa.first && wa.last < n);
                CHECK(wa.first <= idx && idx <= wa.last);
                const int bottom = simulateDraw(g, lc, wa.first, wa.last);
                CHECK(bottom >= 0);
                CHECK(bottom <= g.composer_top);
            }
            // chatSelScroll puts the selected message at the bottom; chatWindowAt must show it.
            const int s_scroll = om::ui::chatSelScroll(idx, n);
            const om::mc::Window ws =
                om::mc::chatWindowAt(lc, n, sp.line_h, sp.gap_h, g.area_height, s_scroll);
            CHECK(ws.first <= idx && idx <= ws.last);
        }
        printf("  %-6s line=%d head=%d gap=%d composer=%d area_h=%d composer_top=%d\n",
               om::mc::msgSizeLabel(s), sp.line_h, sp.head_h, sp.gap_h, sp.composer_h, g.area_height,
               g.composer_top);
    }
}

// ------------------------------------------------------------------------------------------ 5. NVS + cycle
void testStoredAndCycle() {
    printf("test  NVS default: absent = Small; cycle order Small -> Medium -> Large -> Small\n");
    // ABSENT key is today's Small, whatever stale value the caller passes.
    CHECK(om::mc::msgSizeFromStored(false, 0) == om::mc::MsgSize::Small);
    CHECK(om::mc::msgSizeFromStored(false, 1) == om::mc::MsgSize::Small);
    CHECK(om::mc::msgSizeFromStored(false, 2) == om::mc::MsgSize::Small);
    CHECK(om::mc::msgSizeFromStored(false, 255) == om::mc::MsgSize::Small);
    // Present valid bytes round-trip.
    CHECK(om::mc::msgSizeFromStored(true, 0) == om::mc::MsgSize::Small);
    CHECK(om::mc::msgSizeFromStored(true, 1) == om::mc::MsgSize::Medium);
    CHECK(om::mc::msgSizeFromStored(true, 2) == om::mc::MsgSize::Large);
    // A corrupt byte falls back to Small, never to a surprise larger font.
    CHECK(om::mc::msgSizeFromStored(true, 3) == om::mc::MsgSize::Small);
    CHECK(om::mc::msgSizeFromStored(true, 255) == om::mc::MsgSize::Small);

    CHECK_STR(om::mc::msgSizeLabel(om::mc::MsgSize::Small), "Small");
    CHECK_STR(om::mc::msgSizeLabel(om::mc::MsgSize::Medium), "Medium");
    CHECK_STR(om::mc::msgSizeLabel(om::mc::MsgSize::Large), "Large");

    CHECK(om::mc::msgSizeNext(om::mc::MsgSize::Small) == om::mc::MsgSize::Medium);
    CHECK(om::mc::msgSizeNext(om::mc::MsgSize::Medium) == om::mc::MsgSize::Large);
    CHECK(om::mc::msgSizeNext(om::mc::MsgSize::Large) == om::mc::MsgSize::Small);

    // Six cycles visit each size twice, in order, with no skipped or repeated-in-a-row size.
    om::mc::MsgSize s = om::mc::MsgSize::Small;
    const om::mc::MsgSize want[] = {om::mc::MsgSize::Medium, om::mc::MsgSize::Large, om::mc::MsgSize::Small,
                                    om::mc::MsgSize::Medium, om::mc::MsgSize::Large, om::mc::MsgSize::Small};
    for (int i = 0; i < 6; ++i) {
        s = om::mc::msgSizeNext(s);
        CHECK(s == want[i]);
    }
}

// ------------------------------------------------------------------------------------------ 6. coalesced save
void testCoalescedSave() {
    printf("test  the coalesced NVS write: many cycles = one byte, ~2 s after the last, exact instants\n");
    CHECK_EQ(om::mc::kMsgSizeSaveIdleMs, 2000);
    om::mc::MsgSizeSave save;
    save.changed(om::mc::MsgSize::Medium, 1000);
    CHECK(!save.due(2999));
    CHECK(save.due(3000));
    om::mc::MsgSize got = om::mc::MsgSize::Small;
    CHECK(save.take(3000, &got));
    CHECK(got == om::mc::MsgSize::Medium);
    CHECK(!save.take(5000, &got));   // nothing pending after the write

    // Two quick cycles: one write, the LAST value, timed from the last change.
    save.changed(om::mc::MsgSize::Large, 5000);
    save.changed(om::mc::MsgSize::Small, 5500);
    CHECK(!save.due(7499));
    CHECK(save.due(7500));
    CHECK(save.take(7500, &got));
    CHECK(got == om::mc::MsgSize::Small);

    // touch re-arms the window, like bright_store's touch.
    save.changed(om::mc::MsgSize::Medium, 10000);
    save.touch(11500);
    CHECK(!save.due(13499));
    CHECK(save.due(13500));
    save.clear();
    CHECK(!save.due(20000));
}

// ------------------------------------------------------------------------------------------ 7. reset + cache
void testResetAndCacheOnChange() {
    printf("test  a real size change resets scroll/selection and drops the wrap cache; same size does not\n");
    om::mc::ChatSizeReset same = om::mc::chatSizeReset(om::mc::MsgSize::Medium, om::mc::MsgSize::Medium);
    CHECK(!same.reset_scroll && !same.reset_selection && !same.reset_cache);

    for (int i = 0; i < om::mc::kMsgSizeCount; ++i) {
        const om::mc::MsgSize a = (om::mc::MsgSize)i;
        const om::mc::MsgSize b = (om::mc::MsgSize)((i + 1) % om::mc::kMsgSizeCount);
        const om::mc::ChatSizeReset r = om::mc::chatSizeReset(a, b);
        CHECK(r.reset_scroll && r.reset_selection && r.reset_cache);
    }

    // Simulate the open chat's state across a change: scroll back, a selection up, cache warm.
    int  scroll          = 4;
    bool selecting       = true;
    bool cache_valid     = true;
    bool wrap_cache_full = true;
    const om::mc::ChatSizeReset r = om::mc::chatSizeReset(om::mc::MsgSize::Small, om::mc::MsgSize::Large);
    if (r.reset_scroll) scroll = 0;
    if (r.reset_selection) selecting = false;
    if (r.reset_cache) {
        cache_valid     = false;
        wrap_cache_full = false;
    }
    CHECK_EQ(scroll, 0);
    CHECK(!selecting);
    CHECK(!cache_valid && !wrap_cache_full);

    // The wrap cache key includes the size AND the body face: a wrap made at Small is not served at Medium.
    const int kSmall  = om::mc::chatWrapKey(om::mc::MsgSize::Small);
    const int kMedium = om::mc::chatWrapKey(om::mc::MsgSize::Medium);
    const int kLarge  = om::mc::chatWrapKey(om::mc::MsgSize::Large);
    CHECK(kSmall != kMedium && kMedium != kLarge && kSmall != kLarge);
    CHECK_EQ(kSmall & 0xFF, (int)om::mc::msgSizeSpec(om::mc::MsgSize::Small).body_face);
    CHECK_EQ(kLarge & 0xFF, (int)om::mc::msgSizeSpec(om::mc::MsgSize::Large).body_face);

    // Real wraps with the real faces: the same text is LONGER in lines at the bigger body face, and the
    // cache stores both separately under their own keys.
    const char* text = "The quick brown fox jumps over the lazy dog and keeps running along the long path home.";
    const int   width = 660;
    om::mc::WrapCache cache;
    const om::mc::Wrapped ws = om::mc::wrapText(text, width, fontMeasure, (void*)fontForMsgFace(
                                                                               om::mc::msgSizeSpec(om::mc::MsgSize::Small).body_face));
    const om::mc::Wrapped wl = om::mc::wrapText(text, width, fontMeasure, (void*)fontForMsgFace(
                                                                               om::mc::msgSizeSpec(om::mc::MsgSize::Large).body_face));
    CHECK(ws.count >= 1 && ws.count <= om::mc::kMaxLines);
    CHECK(wl.count >= 1 && wl.count <= om::mc::kMaxLines);
    CHECK(wl.count >= ws.count);   // the larger face cannot need fewer lines
    // kMaxLines stays 4 and the cut is still "..." (clipped flag), at every size.
    CHECK_EQ(om::mc::kMaxLines, 4);
    const char* very_long =
        "one two three four five six seven eight nine ten eleven twelve thirteen fourteen "
        "fifteen sixteen seventeen eighteen nineteen twenty twenty-one twenty-two twenty-three "
        "twenty-four twenty-five twenty-six twenty-seven twenty-eight twenty-nine thirty "
        "thirty-one thirty-two thirty-three thirty-four thirty-five thirty-six thirty-seven "
        "thirty-eight thirty-nine forty";
    const om::mc::Wrapped clipped = om::mc::wrapText(very_long, width, fontMeasure,
                                                     (void*)fontForMsgFace(om::mc::MsgFace::Title));
    CHECK_EQ(clipped.count, om::mc::kMaxLines);
    CHECK(clipped.clipped);

    cache.put(1, kSmall, width, text, ws);
    const om::mc::Wrapped* hitS = cache.find(1, kSmall, width, text);
    CHECK(hitS != nullptr);
    CHECK_EQ(hitS->count, ws.count);
    CHECK(cache.find(1, kMedium, width, text) == nullptr);   // size is part of the key: no stale hit
    cache.put(1, kMedium, width, text, ws);
    CHECK(cache.find(1, kSmall, width, text) != nullptr);
    CHECK(cache.find(1, kMedium, width, text) != nullptr);
    CHECK(cache.find(1, kLarge, width, text) == nullptr);
}

// ------------------------------------------------------------------------------------------ 8. ARMED
void testArmedDrawMatchesWrap() {
    printf("test  ARMED: wrap (main.cpp) and draw (chat_page.cpp) use the SAME body face and line height\n");
    for (int i = 0; i < om::mc::kMsgSizeCount; ++i) {
        const om::mc::MsgSize      s = (om::mc::MsgSize)i;
        const om::mc::MsgSizeSpec& w = om::mc::chatWrapStyle(s);
        const om::mc::MsgSizeSpec& d = om::mc::chatDrawStyle(s);
        const om::mc::MsgSizeSpec& t = om::mc::msgSizeSpec(s);
        if (w.body_face != d.body_face || w.line_h != d.line_h || w.head_h != d.head_h ||
            w.gap_h != d.gap_h) {
            printf("FAIL armed %s: wrap(face=%d line=%d head=%d gap=%d) != draw(face=%d line=%d head=%d gap=%d)\n",
                   om::mc::msgSizeLabel(s), (int)w.body_face, (int)w.line_h, (int)w.head_h, (int)w.gap_h,
                   (int)d.body_face, (int)d.line_h, (int)d.head_h, (int)d.gap_h);
            ++g_checks;
            ++g_failures;
            return;
        }
        // And both are the ONE table row (not two copies that happen to agree today).
        CHECK(d.body_face == t.body_face && d.line_h == t.line_h);
        CHECK(w.body_face == t.body_face && w.line_h == t.line_h);
        // The wrap cache key names the SAME body face the draw will use.
        CHECK_EQ(om::mc::chatWrapKey(s) & 0xFF, (int)d.body_face);
        printf("  armed %-6s wrap/draw face=%d line=%d head=%d gap=%d (identical)\n", om::mc::msgSizeLabel(s),
               (int)d.body_face, d.line_h, d.head_h, d.gap_h);
    }
}

}  // namespace

int main() {
    if (!loadFaces()) {
        printf("FAIL: could not read main/fonts/*.bin (run from test/host via run.sh)\n");
        return 1;
    }
    testTableAndFaces();
    testIncomingStampClearsBodyX0();
    testComposerAndMessageAreaNeverOverlap();
    testWindowAndSelectionConsistency();
    testStoredAndCycle();
    testCoalescedSave();
    testResetAndCacheOnChange();
    testArmedDrawMatchesWrap();
    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
