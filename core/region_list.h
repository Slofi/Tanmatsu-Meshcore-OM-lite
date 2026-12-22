// SPDX-License-Identifier: MIT
// S552-H: the saved region list behind the Chat page's quick-set picker and the Settings > Chat >
// Region / scope page.
//
// The list is deliberately plain C++17 and lives in core/ so the host test drives exactly the add,
// dedupe, cap, seed, remove and serialize rules the device runs. The device glue
// (main/region_store.cpp) only owns the NVS handle and calls these functions.
//
// Rules:
//   * at most kRegionListMax (12) names; the newest applied name sits at the front;
//   * every stored name is the canonical form from scopeNameCanonical() (no leading '#', case kept,
//     1..30 characters);
//   * adding a name that is already present changes nothing (no duplicate, order kept);
//   * adding when the list is full drops the OLDEST (last) name;
//   * first start (no NVS key) seeds si, eu, europe in that order;
//   * the serialized form is a NUL-terminated comma-separated string of canonical names. A comma can
//     never appear in a canonical scope name (scopeNameChar refuses it), so the format is unambiguous
//     and the empty string is the empty list.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "channel_scope.h"

namespace meshcore {

constexpr int kRegionListMax = 12;

// 12 names of 30 characters joined by 11 commas, plus the NUL terminator.
constexpr size_t kRegionListEncodedMax =
    (size_t)kRegionListMax * (size_t)kScopeNameMax + (size_t)(kRegionListMax - 1) + 1;

struct RegionList {
    uint8_t count = 0;
    char    name[kRegionListMax][kScopeNameMax + 1] = {};
};

// The first-start seed: si, eu, europe (shown as #si, #eu, #europe). Clears anything already in `list`.
void regionListSeed(RegionList& list);

// Canonicalize `typed` and add it to the FRONT when it is not already present. Returns true only when
// the list changed; false for a refused name or a duplicate. Case matters, so "si" and "SI" are two.
bool regionListAdd(RegionList& list, const char* typed);

// Remove one canonical name (accepts "#si" or "si"). True when a row was removed. Channels using the
// region keep their scope: this only edits the saved list.
bool regionListRemove(RegionList& list, const char* typed);

// Exact membership after canonicalization (case sensitive).
bool regionListContains(const RegionList& list, const char* typed);

// Comma-separated NUL-terminated encoding. Returns the length written (0 for an empty list), or -1
// when `out` is null or too small.
int regionListEncode(const RegionList& list, char* out, size_t cap);

// Decode a comma-separated string into `out`. Invalid or empty segments are skipped, duplicates are
// ignored and the result is capped at kRegionListMax. Returns the number of names kept. This never
// seeds: the caller decides "first start" by whether the NVS key exists.
int regionListDecode(const char* text, RegionList& out);

}  // namespace meshcore
