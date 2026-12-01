// SPDX-License-Identifier: MIT
// S530 round O (O0): the 5 s frame-cost window. Pins the arithmetic the glass numbers are read through:
// rounded 0.1 ms averages, real maxima, per-window reset, and "no frames = no line".
// The FIRST check is ARMED: the old code had no such window at all (this header did not exist), so it fails
// to compile/run against v128 — the behaviour it pins (no line when nothing was drawn) is new here.
#include <stdio.h>
#include <string.h>

#include "frame_stats.h"

namespace {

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

#define CHECK_STR(got, want)                                                      \
    do {                                                                          \
        ++g_checks;                                                               \
        if (strcmp((got), (want)) != 0) {                                         \
            ++g_failures;                                                         \
            printf("FAIL %s:%d  got \"%s\" want \"%s\"\n", __FILE__, __LINE__, (got), \
                   (want));                                                       \
            return;                                                               \
        }                                                                         \
    } while (0)

// 1. ARMED: an idle window (frames drawn: none) produces NO line, and due() only fires after 5 s.
void testIdleWindow() {
    om::ui::FrameStats s;
    CHECK(!s.due(1000));   // starts the clock; never a line straight away
    CHECK(!s.due(3000));
    CHECK(s.due(6000));
    char line[256];
    CHECK_EQ(s.format(6000, line, sizeof(line)), 0);
    CHECK_STR(line, "");
    s.reset(6000);
    CHECK_EQ(s.frames, 0);
}

// 2. Averages round to 0.1 ms and the maxima are the real peaks, in the exact wording the log carries.
void testAverageAndMax() {
    om::ui::FrameStats s;
    s.reset(1000);
    s.frame(12000, 21000);   // 12.0 / 21.0
    s.frame(13000, 22000);   // 13.0 / 22.0
    s.frame(41000, 47000);   // 41.0 / 47.0  (the measured Map peaks)
    s.input(0);
    s.input(0);
    s.input(3);              // one drained batch of 3 extra events
    char line[256];
    CHECK_EQ(s.format(6000, line, sizeof(line)), 3);
    CHECK_STR(line,
              "frames 3 in 5000 ms: compose avg 22.0 max 41 ms, present avg 30.0 max 47 ms, "
              "input 3 handled, 3 coalesced");
}

// 3. Rounding: 2 frames of 10.05 ms are 10.1 ms, not 10.0.
void testRoundsUp() {
    om::ui::FrameStats s;
    s.reset(0);
    s.frame(10050, 20050);
    s.frame(10050, 20050);
    char line[256];
    (void)s.format(10, line, sizeof(line));
    CHECK(strstr(line, "compose avg 10.1 max 10 ms") != nullptr);
    CHECK(strstr(line, "present avg 20.1 max 20 ms") != nullptr);
}

// 4. reset() starts a new window: counts, sums and maxima all go back to zero.
void testReset() {
    om::ui::FrameStats s;
    s.reset(0);
    s.frame(50000, 60000);
    s.input(2);
    CHECK_EQ(s.frames, 1);
    s.reset(5000);
    CHECK_EQ(s.frames, 0);
    CHECK_EQ(s.inputs, 0);
    CHECK_EQ(s.coalesced, 0);
    CHECK_EQ(s.compose_us_max, 0);
    CHECK_EQ(s.present_us_max, 0);
    CHECK_EQ(s.compose_us_sum, 0);
    CHECK_EQ(s.present_us_sum, 0);
    CHECK(!s.due(9999));
    CHECK(s.due(10000));
}

}  // namespace

int main() {
    testIdleWindow();
    testAverageAndMax();
    testRoundsUp();
    testReset();
    if (g_failures == 0) {
        printf("test_frame_stats: %d checks, 0 failures\n", g_checks);
        return 0;
    }
    printf("test_frame_stats: %d checks, %d FAILURES\n", g_checks, g_failures);
    return 1;
}
