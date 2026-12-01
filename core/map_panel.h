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

// ------------------------------------------------------------------------ S530 round O (O4): the HEARD box
// The HEARD tab now has a real "nothing selected" state, exactly like NODES. The rule, pinned by the host test:
//   · nothing selected + either arrow -> the NEWEST row (index 0);
//   · Up on the TOP row -> nothing selected again, and the list scrolls back to the top;
//   · Down on the last row clamps at the last row (no wrap);
//   · a new packet inserting a row above a real selection does NOT move it (mapPanelResync keeps that by
//     fingerprint); this function only moves the index after a key.
// `rows` is the visible window height (kHeardRows on the device), passed in so this header stays pure.
struct MapHeardSel {
    bool valid  = false;
    int  sel    = 0;
    int  scroll = 0;
};

inline MapHeardSel mapHeardSelStep(bool valid, int sel, int scroll, int count, int rows, int delta) {
    MapHeardSel r;
    if (count <= 0 || rows <= 0) return r;   // no rows: nothing can be selected
    if (!valid) {
        // Nothing selected + either arrow = the newest row (the S526 rA rule, kept).
        r.valid  = true;
        r.sel    = 0;
        r.scroll = 0;
        return r;
    }
    int base = sel;
    if (base < 0) base = 0;
    if (base >= count) base = count - 1;
    const int next = base + delta;
    if (next < 0) {
        // Up from the top row: NOTHING selected (fp 0 in main.cpp), and the list sits at the top.
        return r;
    }
    r.valid  = true;
    r.sel    = next >= count ? count - 1 : next;   // Down on the last row clamps, never wraps
    r.scroll = scroll < 0 ? 0 : scroll;
    if (r.sel < r.scroll) r.scroll = r.sel;
    if (r.sel >= r.scroll + rows) r.scroll = r.sel - rows + 1;
    if (r.scroll < 0) r.scroll = 0;
    return r;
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
