// SPDX-License-Identifier: MIT
// S552 K1: the Nodes page's empty-store wording. The old line claimed an advert at start and every 3 hours;
// since S514 the automatic advert is Off by default and the interval is a Settings choice. These helpers keep
// the sentence tied to the live stored value, and the advert hint tied to what 'a' really opens.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "settings.h"

namespace om {
namespace ui {

inline void nodeEmptyAdvertLine(uint32_t interval_seconds, char* out, size_t cap) {
    if (out == nullptr || cap == 0) return;
    snprintf(out, cap, "Automatic advert: %s",
             tm::advertIntervalLabel(tm::advertIntervalFromSeconds(interval_seconds)));
}

inline const char* nodeEmptyAdvertHint() {
    return "\"a\" opens the advert sheet (Local / Flood).";
}

}  // namespace ui
}  // namespace om
