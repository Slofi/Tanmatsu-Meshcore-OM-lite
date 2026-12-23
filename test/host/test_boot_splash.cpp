// SPDX-License-Identifier: MIT
// S551-D: the boot splash's pure rules (core/boot_splash_logic.cpp): deterministic sky, no node under
// the title plate, at most two shooting stars, the twinkle range, the frame limiter and the hold caps.
#include <stdio.h>
#include <string.h>

#include "boot_splash_logic.h"

namespace {

using namespace om::boot;

int g_checks   = 0;
int g_failures = 0;

#define CHECK(cond)                                                       \
    do {                                                                  \
        ++g_checks;                                                       \
        if (!(cond)) {                                                    \
            printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);        \
            ++g_failures;                                                 \
            return;                                                       \
        }                                                                 \
    } while (0)

#define CHECK_EQ(got, want)                                                       \
    do {                                                                          \
        ++g_checks;                                                               \
        const long g_ = (long)(got), w_ = (long)(want);                           \
        if (g_ != w_) {                                                           \
            ++g_failures;                                                         \
            printf("FAIL %s:%d  %s == %s (got %ld, want %ld)\n", __FILE__, __LINE__, \
                   #got, #want, g_, w_);                                          \
            return;                                                               \
        }                                                                         \
    } while (0)

// 1. Same seed -> the same sky, field for field; the first nine stars are the fixed nodes.
void testSameSeedSameSky() {
    Starfield a;
    Starfield b;
    buildStarfield(a, kStarfieldSeed);
    buildStarfield(b, kStarfieldSeed);
    for (int i = 0; i < kStarCount; ++i) {
        CHECK_EQ(a.stars[i].x, b.stars[i].x);
        CHECK_EQ(a.stars[i].y, b.stars[i].y);
        CHECK_EQ(a.stars[i].bright, b.stars[i].bright);
        CHECK_EQ(a.stars[i].node, b.stars[i].node);
        CHECK_EQ(a.stars[i].periodMs, b.stars[i].periodMs);
        CHECK_EQ(a.stars[i].phaseMs, b.stars[i].phaseMs);
    }
    for (int i = 0; i < kNodeCount; ++i) {
        CHECK_EQ(a.stars[i].x, kNodes[i].x);
        CHECK_EQ(a.stars[i].y, kNodes[i].y);
        CHECK_EQ(a.stars[i].bright, 2);
        CHECK_EQ(a.stars[i].node, i);
    }
    for (int i = kNodeCount; i < kStarCount; ++i) {
        CHECK_EQ(a.stars[i].node, 0xFF);
        CHECK(a.stars[i].periodMs >= 1500 && a.stars[i].periodMs <= 4000);
        CHECK(a.stars[i].phaseMs < a.stars[i].periodMs);
    }
    // A different seed must actually rebuild the random part (the fixed node table stays put).
    Starfield c;
    buildStarfield(c, 0x12345678u);
    bool differs = false;
    for (int i = kNodeCount; i < kStarCount; ++i) {
        if (c.stars[i].x != a.stars[i].x || c.stars[i].y != a.stars[i].y) differs = true;
    }
    CHECK(differs);
}

// 2. No node sits inside the text plate (or its wider trail guard).
void testNoNodeUnderPlate() {
    for (int i = 0; i < kNodeCount; ++i) {
        const Node& n = kNodes[i];
        CHECK(!pointInRect(n.x, n.y, kPlateRect));
        CHECK(!pointInRect(n.x, n.y, kTrailGuard));
        CHECK(n.x >= kHeadGlowR && n.x < kScreenW - kHeadGlowR);
        CHECK(n.y >= kHeadGlowR && n.y < kScreenH - kHeadGlowR);
    }
}

// 3. At most two shooting stars are ever in the air, each from one node to ANOTHER, and every path
// stays out of the text plate's guard. Over a minute the scheduler does use both slots.
void testAtMostTwoShootingStars() {
    State s;
    reset(s, 0xC0FFEEu, 1000);
    int max_active = 0;
    for (uint32_t t = 1000; t <= 61000; t += 7) {
        advance(s, t);
        int active = 0;
        for (int i = 0; i < kMaxShots; ++i) {
            const Shot& sh = s.shots[i];
            if (!sh.active) continue;
            ++active;
            CHECK(sh.from < kNodeCount && sh.to < kNodeCount);
            CHECK(sh.from != sh.to);
            CHECK(shotPairOk(sh.from, sh.to));
            CHECK(sh.durMs > 0);
        }
        CHECK_EQ(active, s.inFlight);
        CHECK(active <= kMaxShots);
        if (active > max_active) max_active = active;
    }
    CHECK_EQ(max_active, kMaxShots);   // two are allowed AND reached
    CHECK(s.arrivals > 0);
}

// 4. Timing caps: at least 1500 ms of animation after boot, a 2000 ms hold, hard cap 2500 ms.
void testTimingCaps() {
    CHECK(kMinAfterBootMs >= 1500);
    CHECK(kHoldAfterBootMs >= kMinAfterBootMs);
    CHECK(kHoldAfterBootMs <= kHardCapAfterBootMs);
    CHECK_EQ(kHardCapAfterBootMs, 2500);
    const uint32_t boot = 5000;
    CHECK_EQ(holdAfterBootMs(boot, boot), 0);
    CHECK_EQ(holdAfterBootMs(boot + 1499, boot), 1499);
    CHECK_EQ(holdAfterBootMs(boot + 2000, boot), 2000);
    CHECK_EQ(holdAfterBootMs(boot + 9000, boot), kHardCapAfterBootMs);
    CHECK(!splashMayEnd(boot + 1499, boot, false));   // never before the 1500 ms minimum
    CHECK(!splashMayEnd(boot + kHoldAfterBootMs - 1, boot, false));
    CHECK(splashMayEnd(boot + kHoldAfterBootMs, boot, false));
    CHECK(splashMayEnd(boot + 10, boot, true));       // a key ends it at once
    CHECK(splashMayEnd(boot + 5000, boot, false));    // hard cap
    // The 33 ms frame limiter.
    uint32_t last = 0;
    CHECK(frameDue(0, last));
    CHECK(!frameDue(32, last));
    CHECK(frameDue(33, last));
    uint32_t last2 = 1000;
    CHECK(!frameDue(1032, last2));
    CHECK(frameDue(1033, last2));
}

// 6. S555-A, ARMED: the frame-position clock is fixed-step, never wall time. A stalled frame (wall gap
//    500 ms here) must advance the picture by exactly one kFrameMs step. If frameClockNext goes back to
//    the old wall-time position clock (position = wallNowMs), the ARMED check fails by 467 ms and a
//    shooting star would jump ~150 px in one frame.
void testFrameClockIgnoresWallStall() {
    FrameClock c;
    frameClockBegin(c, 1000);
    CHECK_EQ(frameClockPositionMs(c), 1000);
    CHECK_EQ(c.frames, 1);
    const uint32_t at0 = frameClockPositionMs(c);

    const uint32_t at1 = frameClockNext(c, 1000 + kFrameMs);   // a normal 33 ms frame
    CHECK_EQ(at1 - at0, kFrameMs);
    CHECK_EQ(c.wallGapMs, kFrameMs);

    // ARMED: a 500 ms wall stall between frames must still be one 33 ms motion step.
    const uint32_t at2 = frameClockNext(c, 1000 + kFrameMs + 500);
    CHECK_EQ(at2 - at1, kFrameMs);
    CHECK_EQ(c.wallGapMs, 500);
    CHECK_EQ(c.frames, 3);

    // The same clock drives the real shooting-star position: at at2 the star is where the 33 ms step
    // puts it, never 500 ms ahead.
    State s;
    reset(s, 0xC0FFEEu, 1000);
    CHECK(s.shots[0].active);
    CHECK(s.shots[0].durMs > 0);
    const Node p2 = shotPoint(s.shots[0], at2);
    const Node want2 = shotPoint(s.shots[0], at1 + kFrameMs);
    CHECK_EQ(p2.x, want2.x);
    CHECK_EQ(p2.y, want2.y);
    const Node wall2 = shotPoint(s.shots[0], at1 + 500);
    CHECK(p2.x != wall2.x || p2.y != wall2.y);   // the old wall-time clock would have jumped here
}

// 7. S555-A diagnostics: frames, average/max frame time, longest gap, and reset.
void testFrameStats() {
    FrameStats st;
    frameStatsReset(st);
    CHECK_EQ(st.frames, 0);
    CHECK_EQ(st.frameUsSum, 0);
    CHECK_EQ(st.frameUsMax, 0);
    CHECK_EQ(st.gapUsMax, 0);
    CHECK_EQ(frameStatsAvgUs(st), 0);

    frameStatsAdd(st, 10000, 0);       // first frame: no gap yet
    frameStatsAdd(st, 20000, 33000);
    frameStatsAdd(st, 30000, 500000);
    CHECK_EQ(st.frames, 3);
    CHECK_EQ(st.frameUsSum, 60000);
    CHECK_EQ(frameStatsAvgUs(st), 20000);
    CHECK_EQ(st.frameUsMax, 30000);
    CHECK_EQ(st.gapUsMax, 500000);

    frameStatsReset(st);
    CHECK_EQ(st.frames, 0);
    CHECK_EQ(st.frameUsSum, 0);
    CHECK_EQ(st.frameUsMax, 0);
    CHECK_EQ(st.gapUsMax, 0);
}

// 5. Twinkle always stays inside 25-100 % white; blend endpoints are exact; the ring fades monotonically.
void testTwinkleAndRing() {
    Starfield f;
    buildStarfield(f, kStarfieldSeed);
    int low = 0, high = 0;
    for (uint32_t t = 0; t < 5000; t += 37) {
        for (int i = 0; i < kStarCount; ++i) {
            const uint8_t b = starBrightness(f.stars[i], t);
            CHECK(b >= 64 && b <= 255);
            if (b < 128) ++low;
            if (b >= 200) ++high;
        }
    }
    CHECK(low > 0 && high > 0);
    CHECK_EQ(blend565(0x1234, 0xABCD, 0), 0x1234);
    CHECK_EQ(blend565(0x1234, 0xABCD, 255), 0xABCD);

    Ring r;
    r.active = true;
    r.node = 0;
    r.startMs = 1000;
    int16_t prev_r = 0;
    uint8_t prev_a = 255;
    for (uint32_t t = 1000; t <= 1000 + kRingMs; t += 50) {
        CHECK(ringActive(r, t) || t == 1000 + kRingMs);
        const int16_t rad = ringRadius(r, t);
        const uint8_t a   = ringOpacity(r, t);
        CHECK(rad >= prev_r);
        CHECK(a <= prev_a);
        prev_r = rad;
        prev_a = a;
    }
    CHECK_EQ(ringRadius(r, 1000 + kRingMs), kRingEndR);
    CHECK_EQ(ringOpacity(r, 1000 + kRingMs), 0);
}

}  // namespace

int main() {
    testSameSeedSameSky();
    testNoNodeUnderPlate();
    testAtMostTwoShootingStars();
    testTimingCaps();
    testFrameClockIgnoresWallStall();
    testFrameStats();
    testTwinkleAndRing();
    if (g_failures == 0) {
        printf("test_boot_splash: %d checks, 0 failures\n", g_checks);
        return 0;
    }
    printf("test_boot_splash: %d checks, %d FAILURES\n", g_checks, g_failures);
    return 1;
}
