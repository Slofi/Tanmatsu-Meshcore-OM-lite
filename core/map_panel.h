// SPDX-License-Identifier: MIT
// S527 rA: the Map panel's second list, NODES. The list shows every contact heard FROM THE AIR this boot,
// newest first (core/mc_store.h Contact::boot_heard_ms, contactsBootHeardOrder). Everything here is pure so
// the host test pins the order, the age words and the "selection follows the node's KEY" rule.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "mc_store.h"
#include "rx_menu.h"

namespace om {
namespace ui {

enum class MapTab : uint8_t { Heard = 0, Nodes = 1 };
constexpr int kMapTabCount = 2;
constexpr int kMapTabHeard = 0;
constexpr int kMapTabNodes = 1;

// Left/Right on the LIST clamps at the two ends (there is no third tab to wrap to).
inline int mapTabStep(int tab, int delta) {
    int t = tab + delta;
    if (t < 0) t = 0;
    if (t >= kMapTabCount) t = kMapTabCount - 1;
    return t;
}

// The NODES row's age, in the ticket's four shapes: "now", "45 s", "3 min", "2 h". A clock that went
// backwards (wrap, a restored field) reads "now", never a negative age.
inline void mapNodeAgeText(uint32_t now_ms, uint32_t heard_ms, char* out, size_t cap) {
    if (out == nullptr || cap == 0) return;
    uint32_t age = now_ms - heard_ms;
    if (heard_ms == 0 || (int32_t)age < 0) age = 0;
    if (age < 1000) snprintf(out, cap, "now");
    else if (age < 60000) snprintf(out, cap, "%u s", (unsigned)(age / 1000));
    else if (age < 3600000) snprintf(out, cap, "%u min", (unsigned)(age / 60000));
    else snprintf(out, cap, "%u h", (unsigned)(age / 3600000));
}

// The contact's advert path bytes as the HEARD rows' hop badge. Contact::path_len is BYTES of path, and the
// contact record keeps no hash size, so the honest available statement is 0 = DIR, N bytes = the HEARD badge's
// "NH" (we pass the same number as both count and placed, because no part of an advert path is placed here).
inline void mapNodeHopText(uint8_t path_len, char* out, size_t cap) {
    rxHopBadge(path_len, (int)path_len, out, cap);
}

// The one-letter type tag, in the same colours the map's node markers use (nodeTypeColour in nodes_page.h).
inline const char* mapNodeTypeTag(uint8_t type) {
    switch (type) {
        case 1: return "C";   // client / chat
        case 2: return "R";   // repeater
        case 3: return "M";   // room
        case 4: return "S";   // sensor
        default: return "?";
    }
}

// WHERE the selected node is in the CURRENT order, by its full key. -1 means it is no longer in the list and
// the panel falls to "nothing selected" (the same rule the HEARD panel uses for a fingerprint). This is what
// keeps the box on a node when a newer advert inserts a row above it.
inline int mapNodeSelIndexForKey(const mc::ContactStore& s, const int* order, int count,
                                 const uint8_t pub[32]) {
    if (pub == nullptr || order == nullptr || s.c == nullptr) return -1;
    for (int i = 0; i < count; ++i) {
        const int idx = order[i];
        if (idx >= 0 && idx < (int)s.count && memcmp(s.c[idx].pub, pub, 32) == 0) return i;
    }
    return -1;
}

}  // namespace ui
}  // namespace om
