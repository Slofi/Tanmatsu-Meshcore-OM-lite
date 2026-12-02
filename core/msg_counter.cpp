// SPDX-License-Identifier: MIT
#include "msg_counter.h"

#include <stdio.h>
#include <string.h>

#include "msg_split.h"

namespace om {
namespace mc {

MessageCounter messageCounter(const char* text, size_t limit) {
    MessageCounter out;
    if (text == nullptr) text = "";
    const size_t bytes = strlen(text);

    if (bytes <= limit) {
        const size_t remaining = limit - bytes;
        snprintf(out.text, sizeof(out.text), "%u", (unsigned)remaining);
        out.tone  = remaining <= 20 ? CounterTone::Warn : CounterTone::Dim;
        out.parts = 1;
        return out;
    }

    // OM asks the splitter the moment the draft is over the limit, so the counter and Enter can never
    // disagree about whether it would split or be refused.
    const SplitResult r = splitText(text, limit);
    if (r.error != SplitError::None || r.count > kMaxAutoSplitParts || r.count <= 0) {
        snprintf(out.text, sizeof(out.text), "too long");
        out.tone     = CounterTone::Danger;
        out.parts    = -1;
        out.too_long = true;
        return out;
    }
    snprintf(out.text, sizeof(out.text), "%d msgs", r.count);
    out.tone  = CounterTone::Warn;
    out.parts = r.count;
    return out;
}

}  // namespace mc
}  // namespace om
