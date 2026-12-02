// SPDX-License-Identifier: MIT
// S533 round R (R6): the composer's byte counter, full OverMesh's #mc-byte-counter.
//
// The decision is pure: bytes left while the draft fits one part (dim, warning at <= 20), "N msgs" once the
// splitter would number it (warning), or "too long" with the same refusal Enter uses (danger). The pixel colour
// choice becomes this enum; the page picks the theme colour.
#pragma once

#include <stddef.h>

namespace om {
namespace mc {

enum class CounterTone : unsigned char { Dim = 0, Warn, Danger };

struct MessageCounter {
    char        text[16] = "";
    CounterTone tone     = CounterTone::Dim;
    int         parts    = 0;      // 1 when it fits; N when it would split; -1 when refused
    bool        too_long = false;  // Enter must refuse with "Too long: 6 messages at most"
};

// `limit` is the open chat's part limit (core/msg_limits.h). Bytes are UTF-8 bytes, exactly what the splitter
// counts. `text` may be longer than any composer buffer: only strlen and the splitter are used.
MessageCounter messageCounter(const char* text, size_t limit);

}  // namespace mc
}  // namespace om
