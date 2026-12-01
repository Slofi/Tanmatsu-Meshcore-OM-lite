// SPDX-License-Identifier: MIT
// S530 round P (8): when a "seen point" is allowed to reach the SD card.
//
// A message arriving in the chat you are reading used to append a Meta record at once (fopen/write/
// fflush/fclose per message). The point only has to be durable on leaving the chat, on the goodbye
// path, and at most every 30 s while it moved — the same coalescing rule the node writer uses.
#pragma once

#include <stdint.h>

namespace om {
namespace sdhistory {

constexpr uint32_t kSeenFlushMs = 30000;

// `dirty` means "the pending point is newer than the one on the card". `force` is the leave/goodbye
// path and skips the floor; otherwise the first pending point writes at once and later ones wait 30 s.
inline bool seenWriteDue(bool dirty, uint32_t now_ms, uint32_t last_ms, bool force) {
    if (!dirty) return false;
    if (force) return true;
    if (last_ms == 0) return true;
    return (uint32_t)(now_ms - last_ms) >= kSeenFlushMs;
}

}  // namespace sdhistory
}  // namespace om
