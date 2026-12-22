// SPDX-License-Identifier: MIT
// S552-L (improvement 2): the header-only repaint rule (core/repaint_rule.h) and the strip's portrait
// geometry. Pins: a status-bar-only change takes the Strip path only after a full present of the SAME
// page; a page change, first frame, missing strip buffer or dark screen falls back to Full/None; and the
// strip mapping is the same panel(px, py) = landscape(py, 479 - px) the full rotate uses.
//
// ARMED: the first decision check below fails on the old behaviour (every status change returned Full,
// and there was no RepaintTracker at all). Break RepaintTracker::decide() to return Full for a status-only
// change and this test fails with "got 1 want 2".
#include <stdio.h>
#include <stdint.h>
#include <chrono>
#include <vector>

#include "repaint_rule.h"

namespace {

using om::ui::RepaintMode;
using om::ui::RepaintTracker;

int g_checks   = 0;
int g_failures = 0;

#define CHECK(cond)                                                   \
    do {                                                              \
        ++g_checks;                                                   \
        if (!(cond)) {                                                \
            printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);    \
            ++g_failures;                                             \
        }                                                             \
    } while (0)

#define CHECK_EQ(got, want)                                                          \
    do {                                                                             \
        ++g_checks;                                                                  \
        const long g_ = static_cast<long>(got);                                      \
        const long w_ = static_cast<long>(want);                                     \
        if (g_ != w_) {                                                              \
            printf("FAIL %s:%d  %s == %s (got %ld, want %ld)\n", __FILE__, __LINE__, \
                   #got, #want, g_, w_);                                             \
            ++g_failures;                                                            \
        }                                                                            \
    } while (0)

// The panel the app really drives: 480x800 portrait, 800x480 landscape, 26 px status bar.
constexpr int kPanelW  = 480;
constexpr int kPanelH  = 800;
constexpr int kLandW   = 800;
constexpr int kLandH   = 480;
constexpr int kStatusH = 26;

void geometry() {
    // The status bar (landscape y 0..25) is the right-most 26 px column of the portrait panel.
    CHECK_EQ(om::ui::stripPanelX0(kPanelW, 0, kStatusH), 454);
    CHECK_EQ(om::ui::stripPanelX0(kPanelW, 0, kStatusH) + kStatusH, kPanelW);

    // Four corners of the mapping: panel(px, py) = landscape(py, 479 - px).
    // landscape (lx, ly) -> panel (px = 479 - ly, py = lx) -> strip col = px - 454.
    CHECK_EQ(om::ui::stripPackedIndex(kPanelW, kStatusH, 0, 0, 0), 25);              // left/top -> col 25
    CHECK_EQ(om::ui::stripPackedIndex(kPanelW, kStatusH, 0, 0, kStatusH - 1), 0);    // left/bottom -> col 0
    CHECK_EQ(om::ui::stripPackedIndex(kPanelW, kStatusH, 0, kLandW - 1, 0),
             (kLandW - 1) * kStatusH + kStatusH - 1);
    CHECK_EQ(om::ui::stripPackedIndex(kPanelW, kStatusH, 0, kLandW - 1, kStatusH - 1),
             (kLandW - 1) * kStatusH);

    // Every pixel of the strip lands in a unique slot of the packed h x 800 buffer, and the inverse
    // mapping recovers the same landscape pixel (no column flip or off-by-one).
    std::vector<int> seen((size_t)kStatusH * kPanelH, 0);
    for (int ly = 0; ly < kStatusH; ++ly) {
        for (int lx = 0; lx < kLandW; ++lx) {
            const int idx = om::ui::stripPackedIndex(kPanelW, kStatusH, 0, lx, ly);
            CHECK(idx >= 0 && idx < kStatusH * kPanelH);
            ++seen[(size_t)idx];
            const int packed_row = idx / kStatusH;             // panel_y = landscape_x
            const int packed_col = idx % kStatusH;             // panel_x - px0
            const int panel_x    = 454 + packed_col;
            const int inv_ly     = kPanelW - 1 - panel_x;
            CHECK_EQ(packed_row, lx);
            CHECK_EQ(inv_ly, ly);
        }
    }
    for (int v : seen) CHECK_EQ(v, 1);
}

void decisions() {
    RepaintTracker r;

    // ARMED: the first status-only change after a full present of the Launcher is a STRIP (2), not the old
    // full repaint (1). A status change with no previous full present falls back to the full path.
    CHECK_EQ((int)r.decide(false, true, true, true, 0), (int)RepaintMode::Full);
    r.fullPresented(0);
    CHECK_EQ((int)r.decide(false, true, true, true, 0), (int)RepaintMode::Strip);

    // No change at all: nothing to do.
    CHECK_EQ((int)r.decide(false, false, true, true, 0), (int)RepaintMode::None);

    // A page-content change always wins over a status change.
    CHECK_EQ((int)r.decide(true, true, true, true, 0), (int)RepaintMode::Full);

    // Another page: the previous full present of page 0 does not unlock a strip for page 1.
    CHECK_EQ((int)r.decide(false, true, true, true, 1), (int)RepaintMode::Full);
    r.fullPresented(1);
    CHECK_EQ((int)r.decide(false, true, true, true, 1), (int)RepaintMode::Strip);

    // No strip buffer (e.g. allocation failed or single-frame fallback): full path.
    CHECK_EQ((int)r.decide(false, true, true, false, 1), (int)RepaintMode::Full);

    // Going dark forgets the full present: the first status change after the wake must be full.
    CHECK_EQ((int)r.decide(false, true, false, true, 1), (int)RepaintMode::None);
    CHECK_EQ((int)r.decide(false, true, true, true, 1), (int)RepaintMode::Full);

    // A failed strip blit invalidates explicitly; the next status change is full.
    r.fullPresented(1);
    CHECK_EQ((int)r.decide(false, true, true, true, 1), (int)RepaintMode::Strip);
    r.invalidate();
    CHECK_EQ((int)r.decide(false, true, true, true, 1), (int)RepaintMode::Full);

    // A page-dirty pass while dark is the loop's "compose but do not push" case: the rule says None.
    r.fullPresented(1);
    CHECK_EQ((int)r.decide(true, false, false, true, 1), (int)RepaintMode::None);
    CHECK(!r.have_full);
}

// Host measurement: how much pixel work the strip path avoids. The packing loop uses the SAME index
// helper screen.cpp calls; the full loop is the app's 800x480 tiled-rotate work on one frame. Timing is
// printed, not gated (the CI box is shared); the pixel and byte counts are exact.
void measure() {
    const size_t strip_px = (size_t)kStatusH * kPanelH;
    const size_t full_px  = (size_t)kLandW * kLandH;
    CHECK_EQ(strip_px, 20800);
    CHECK_EQ(full_px, 384000);
    CHECK_EQ(strip_px * 1000 / full_px, 54);   // 5.4 % of the full frame (tenths of a percent)
    CHECK_EQ(strip_px * sizeof(uint16_t), 41600);   // packed strip staging bytes
    CHECK_EQ(full_px * sizeof(uint16_t), 768000);   // full portrait frame bytes

    std::vector<uint16_t> src(full_px, 0x1234);
    std::vector<uint16_t> strip(strip_px, 0);
    std::vector<uint16_t> dst(full_px, 0);
    const int kIters = 50;

    auto t0 = std::chrono::steady_clock::now();
    uint32_t sink = 0;
    for (int it = 0; it < kIters; ++it) {
        for (int ly = 0; ly < kStatusH; ++ly) {
            const uint16_t* row = src.data() + (size_t)ly * kLandW;
            for (int lx = 0; lx < kPanelH; ++lx)
                strip[(size_t)om::ui::stripPackedIndex(kPanelW, kStatusH, 0, lx, ly)] = row[lx];
        }
        sink += strip[(size_t)it % strip.size()];
    }
    auto t1 = std::chrono::steady_clock::now();
    for (int it = 0; it < kIters; ++it) {
        // The same landscape -> portrait mapping as Screen::rotateTiled, full frame.
        for (int ly = 0; ly < kLandH; ++ly) {
            const uint16_t* row = src.data() + (size_t)ly * kLandW;
            for (int lx = 0; lx < kLandW; ++lx)
                dst[(size_t)lx * kPanelW + (size_t)(kPanelW - 1 - ly)] = row[lx];
        }
        sink += dst[(size_t)it % dst.size()];
    }
    auto t2 = std::chrono::steady_clock::now();
    const double strip_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    const double full_ms  = std::chrono::duration<double, std::milli>(t2 - t1).count();
    printf("host measure: strip %zu px vs full %zu px (5.4%%), staging %zu B vs %zu B; %d packs strip %.2f ms "
           "vs full %.2f ms (sink %u)\n",
           strip_px, full_px, strip_px * sizeof(uint16_t), full_px * sizeof(uint16_t), kIters, strip_ms,
           full_ms, (unsigned)sink);
}

}  // namespace

int main() {
    geometry();
    decisions();
    measure();
    printf("test_repaint: %d checks, %d failure%s\n", g_checks, g_failures, g_failures == 1 ? "" : "s");
    return g_failures == 0 ? 0 : 1;
}
