// SPDX-License-Identifier: MIT
// S552-H: the device's saved-region list, stored in NVS "mcch"/"regions" as a NUL-terminated
// comma-separated string of canonical names (for example "si,eu,europe"). The list rules live in
// core/region_list.* and are host-tested; this file only owns the NVS handle.
//
// A missing key on first start seeds si, eu, europe and writes them once. A present empty string is the
// user's empty list and is NOT re-seeded.
#pragma once

#include "region_list.h"

namespace om {
namespace regions {

// Load once (safe to call more than once). The main task calls this after nvs_flash_init; list(),
// add() and remove() also call it lazily.
void begin();

// The live list (loaded/seeded on first use). Read-only for the UI.
const meshcore::RegionList& list();

// Canonicalize and add to the FRONT when not already present; persists once when the list changed.
// Returns false only for a refused name or when NVS refused the write (the old list stays live).
bool add(const char* typed);

// Remove one saved name (accepts "#si" or "si"); persists when a row was removed. Channels using that
// region keep their scope. False when the name was not saved or NVS refused the write.
bool remove(const char* typed);

}  // namespace regions
}  // namespace om
