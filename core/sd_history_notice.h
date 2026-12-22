// SPDX-License-Identifier: MIT
// S552 K6: the one-shot notice when SD history turns itself off mid-run. The transition is what matters:
// once g_ready is false every later append returns early, so the notice is raised exactly once.
#pragma once

namespace om {
namespace ui {

inline constexpr char kSdHistoryStoppedNotice[] =
    "SD history stopped: messages are kept in RAM only";

inline bool sdHistoryStopNeedsNotice(bool was_ready) { return was_ready; }

}  // namespace ui
}  // namespace om
