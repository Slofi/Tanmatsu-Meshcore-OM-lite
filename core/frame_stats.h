// SPDX-License-Identifier: MIT
// S530 round O (O0): the ONE frame-cost window, so the glass can be compared before and after O1/O2/O3.
//
// The app already prints one line per Map frame (compose is measured inside drawMap). That line stays. This
// adds a SUMMARY every 5 s while frames are being drawn, on any page, and nothing per frame:
//
//   frames 42 in 5003 ms: compose avg 12.3 max 41 ms, present avg 21.0 max 47 ms, input 100 handled, 12 coalesced
//
// `coalesced` is the number of input events that were already queued behind the one that woke the loop (O1:
// the drain). `input` counts every event handled, including the ones that caused no frame.
//
// Pure and host-tested (test_frame_stats.cpp): averages are rounded to 0.1 ms, maxima are the real peak, and a
// window with no frames produces NO line but still starts a fresh window.
#pragma once

#include <stdint.h>
#include <stdio.h>

namespace om {
namespace ui {

constexpr uint32_t kFrameStatsWindowMs = 5000;

struct FrameStats {
    uint32_t frames        = 0;
    uint32_t inputs        = 0;
    uint32_t coalesced     = 0;
    int64_t  compose_us_sum = 0;
    int64_t  present_us_sum = 0;
    long     compose_us_max = 0;
    long     present_us_max = 0;
    uint32_t window_start_ms = 0;
    bool     window_started  = false;

    // One frame that really reached the panel (the caller measures compose around the page draw and
    // present around Screen::present()).
    void frame(long compose_us, long present_us) {
        ++frames;
        if (compose_us < 0) compose_us = 0;
        if (present_us < 0) present_us = 0;
        compose_us_sum += compose_us;
        present_us_sum += present_us;
        if (compose_us > compose_us_max) compose_us_max = compose_us;
        if (present_us > present_us_max) present_us_max = present_us;
    }

    // One input event handled. `extra` is the number of further events drained behind it in the same pass
    // (O1); they are not counted twice: each popped event calls input(0), and the batch's extra events are
    // added once with input(extra).
    void input(uint32_t extra = 0) {
        ++inputs;
        coalesced += extra;
    }

    // True once per window. The FIRST call only starts the clock (no line 5 s after boot with no window).
    bool due(uint32_t now_ms) {
        if (!window_started) {
            window_started  = true;
            window_start_ms = now_ms;
            return false;
        }
        return (uint32_t)(now_ms - window_start_ms) >= kFrameStatsWindowMs;
    }

    // Format the CURRENT window into `out`. Returns the frame count (0 = nothing was drawn, the caller must
    // not log a line). The string is deterministic, so the host test pins the wording and the arithmetic.
    uint32_t format(uint32_t now_ms, char* out, size_t cap) const {
        if (out == nullptr || cap == 0) return frames;
        if (frames == 0) {
            out[0] = '\0';
            return 0;
        }
        const uint32_t elapsed = window_started ? (uint32_t)(now_ms - window_start_ms) : 0;
        // Tenths of a millisecond, rounded (sum_us / frames is the mean in us; /100 gives tenths).
        const long compose_tenths = (long)((compose_us_sum + (int64_t)frames * 50) / ((int64_t)frames * 100));
        const long present_tenths = (long)((present_us_sum + (int64_t)frames * 50) / ((int64_t)frames * 100));
        snprintf(out, cap,
                 "frames %u in %u ms: compose avg %ld.%ld max %ld ms, present avg %ld.%ld max %ld ms, "
                 "input %u handled, %u coalesced",
                 (unsigned)frames, (unsigned)elapsed, compose_tenths / 10, compose_tenths % 10,
                 compose_us_max / 1000, present_tenths / 10, present_tenths % 10, present_us_max / 1000,
                 (unsigned)inputs, (unsigned)coalesced);
        return frames;
    }

    // Start a fresh window at `now_ms`. Called after a due() line (or a due() window with no frames, which
    // logs nothing but must not stretch the next window).
    void reset(uint32_t now_ms) {
        frames          = 0;
        inputs          = 0;
        coalesced       = 0;
        compose_us_sum  = 0;
        present_us_sum  = 0;
        compose_us_max  = 0;
        present_us_max  = 0;
        window_start_ms = now_ms;
        window_started  = true;
    }
};

}  // namespace ui
}  // namespace om
