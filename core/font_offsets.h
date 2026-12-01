// SPDX-License-Identifier: MIT
// S530 round P (1): the VLW bitmap offset table, built ONCE at load.
//
// A VLW glyph record carries (code, h, w, advance, dy, dx, pad) but NOT the bitmap offset: the old
// Font::glyph() recomputed it by walking every record before the hit (0..318 records, average ~160).
// This header turns the same walk into a prefix sum at load, so a lookup is a binary search and one
// array read. It is plain C++ so the host test can read the real main/fonts/*.bin blobs and compare
// every entry with the old walk.
#pragma once

#include <stdint.h>

namespace om {
namespace ui {

inline uint32_t fontBe32(const uint8_t* p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

// Bytes of one record; mkvlw.py writes ">IIIIiiI" (7 x 4).
constexpr uint32_t kFontRecordBytes = 28;

// Fill a prefix-sum table for the blob at `data`/`len`: offsets[i] is the first bitmap byte of glyph i
// and offsets[count] is one past the last. `cap` must be at least count + 1. Returns false (and
// writes nothing) for a blob the header rules reject. The caller owns `offsets`.
inline bool fontBuildOffsets(const uint8_t* data, uint32_t len, uint32_t* offsets, uint32_t cap,
                             uint32_t* out_count) {
    if (data == nullptr || offsets == nullptr || len < 24) return false;
    const uint32_t count   = fontBe32(data + 0);
    const uint32_t version = fontBe32(data + 4);
    if (version != 3 || count == 0 || count > 4000) return false;
    if (24u + count * kFontRecordBytes > len) return false;
    if (cap < count + 1) return false;
    offsets[0] = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t* r = data + 24 + i * kFontRecordBytes;
        const uint32_t h = fontBe32(r + 4);
        const uint32_t w = fontBe32(r + 8);
        offsets[i + 1]  = offsets[i] + h * w;
    }
    if (out_count != nullptr) *out_count = count;
    return true;
}

}  // namespace ui
}  // namespace om
