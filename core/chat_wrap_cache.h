// SPDX-License-Identifier: MIT
// S530 round P (2): the chat wrap cache. A message's line breaks depend on (seq, face, width and the
// DRAWN text), and the ring only ever appends, so the same message is wrapped once instead of on every
// frame. Plain C++: the host test drives the same entries the Chat page does.
#pragma once

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "chat_layout.h"

namespace om {
namespace mc {

// One open chat holds at most kMaxMessages lines; 64 entries cover a full channel or DM thread.
constexpr int kWrapCacheEntries = 64;
constexpr int kWrapCacheTextBytes = 160;

struct WrapCacheEntry {
    bool     used         = false;
    uint32_t seq          = 0;
    int      face         = 0;
    int      width        = 0;
    char     text[kWrapCacheTextBytes] = {0};
    Wrapped  wrapped;
};

class WrapCache {
  public:
    void clear() {
        for (int i = 0; i < kWrapCacheEntries; ++i) {
            entries_[i].used = false;
            entries_[i].seq  = 0;
        }
        next_ = 0;
    }

    // The cached result for exactly this key, or nullptr. A seq of 0 is never a cache hit (it is the
    // "not pushed" value in the store, so it cannot identify a message).
    const Wrapped* find(uint32_t seq, int face, int width, const char* text) const {
        if (seq == 0 || text == nullptr) return nullptr;
        for (int i = 0; i < kWrapCacheEntries; ++i) {
            const WrapCacheEntry& e = entries_[i];
            if (!e.used || e.seq != seq || e.face != face || e.width != width) continue;
            if (strncmp(e.text, text, kWrapCacheTextBytes) != 0) continue;
            return &e.wrapped;
        }
        return nullptr;
    }

    // Store a result under the key; the oldest round-robin slot is reused. Returns the stored copy.
    const Wrapped* put(uint32_t seq, int face, int width, const char* text, const Wrapped& w) {
        if (text == nullptr) return nullptr;
        WrapCacheEntry& e = entries_[next_];
        next_ = (next_ + 1) % kWrapCacheEntries;
        e.used    = true;
        e.seq     = seq;
        e.face    = face;
        e.width   = width;
        const size_t n = strnlen(text, sizeof(e.text) - 1);
        memcpy(e.text, text, n);
        e.text[n] = '\0';
        e.wrapped = w;
        return &e.wrapped;
    }

    // Test/telemetry only: how many misses the cache has served since clear().
    uint32_t misses() const { return misses_; }
    void     noteMiss() { ++misses_; }

  private:
    WrapCacheEntry entries_[kWrapCacheEntries];
    int            next_   = 0;
    uint32_t       misses_ = 0;
};

}  // namespace mc
}  // namespace om
