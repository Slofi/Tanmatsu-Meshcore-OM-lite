// SPDX-License-Identifier: MIT
// S530 round P (3): the one text clip, in ONE pass.
//
// The old clipInto() grew a buffer one UTF-8 sequence at a time and re-measured the WHOLE buffer on
// every step (O(L^2) width measurements, each one O(L) glyph lookups). This version keeps a running pen
// and stops at the first unit that would make prefix + "…" too wide. It is plain C++ with a width
// callback so the host test can compare it with the old algorithm on multi-byte and just-fitting text.
#pragma once

#include <stdint.h>
#include <string.h>

#include "../../firmware/src/ui/text_wrap.h"   // textUnitAt: the same units the font measures

namespace om {
namespace ui {

// Measuring a byte range, as the font does. A unit is measured once, never the growing prefix.
using ClipWidthFn = int (*)(void* ctx, const char* ptr, int len);

// How many bytes of `utf8` may be drawn before the ellipsis. `ell_w` is the width of "…"; `cap` is the
// destination buffer size (the old rule kept room for keep + 3 bytes + NUL). Returns 0 when even the
// first unit does not fit with the ellipsis; the caller then draws just "…", exactly as before.
inline int textClipFit(const char* utf8, int max_w, int ell_w, int cap, ClipWidthFn width, void* ctx) {
    if (utf8 == nullptr || max_w <= 0 || width == nullptr || cap <= 4) return 0;
    const int len = (int)strlen(utf8);
    int       keep = 0;
    int       pen  = 0;
    while (keep < len) {
        TextUnit u;
        int      next = textUnitAt(utf8, len, keep, &u);
        if (next <= keep) next = keep + 1;   // never spin on a refused unit
        if (next > len) next = len;
        const int step = next - keep;
        if (keep + step + 3 >= cap) break;   // the old buffer-room rule
        const int adv = u.zero ? 0 : width(ctx, utf8 + keep, step);
        if (pen + adv + ell_w > max_w) break;
        pen += adv;
        keep = next;
    }
    return keep;
}

}  // namespace ui
}  // namespace om
